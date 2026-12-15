from __future__ import annotations

import array
import ctypes
from enum import IntEnum
from fractions import Fraction
import math
from pathlib import Path
from typing import Any, Mapping, Sequence

from .engine import (
    PRESET_PARAM_MAP,
    ParamId,
    PolySynthEngine,
    _coerce_param_value,
    _find_library,
    load_preset,
)
from .fx_and_sampler import SampleZonePlayer, StereoFxEngine
from .pocket_adapters import (
    BackendName,
    PROFILE_REFERENCE,
    _WAVE6_SYMBOLS,
    _f32_ptr,
    _read_wav_stereo_f32,
    _repo_root,
    _sha256_file,
    _validate_backend,
    _write_wav_stereo_pcm16_exclusive,
    measure_aural_buffers,
)

SCHEMA_MIDI_REFERENCE_RENDER = "dsplab.midi-reference-render/v1"
SCHEMA_MIDI_REFERENCE_COMPARE = "dsplab.midi-reference-compare/v1"

WAVE6_SYMBOLS: tuple[str, ...] = _WAVE6_SYMBOLS

_CANONICAL_PARAM_KEYS: tuple[tuple[str, ParamId], ...] = (
    ("waveform", ParamId.WAVEFORM),
    ("cutoff_hz", ParamId.CUTOFF_HZ),
    ("resonance_q", ParamId.RESONANCE_Q),
    ("attack_sec", ParamId.ATTACK_SEC),
    ("decay_sec", ParamId.DECAY_SEC),
    ("sustain_level", ParamId.SUSTAIN_LEVEL),
    ("release_sec", ParamId.RELEASE_SEC),
    ("delay_time_sec", ParamId.DELAY_TIME_SEC),
    ("delay_feedback", ParamId.DELAY_FEEDBACK),
    ("delay_mix", ParamId.DELAY_MIX),
    ("master_gain", ParamId.MASTER_GAIN),
    ("filter_env_amount", ParamId.FILTER_ENV_AMT),
    ("lfo_rate_hz", ParamId.LFO_RATE_HZ),
    ("lfo_depth", ParamId.LFO_DEPTH),
    ("drive", ParamId.DRIVE),
    ("filter_type", ParamId.FILTER_TYPE),
    ("unison_voices", ParamId.UNISON_VOICES),
    ("unison_detune_cents", ParamId.UNISON_DETUNE_CENTS),
    ("pitch_bend_range_semis", ParamId.PITCH_BEND_RANGE_SEMIS),
)


class ScheduledEventKind(IntEnum):
    NOTE_ON_CH = 0
    NOTE_OFF_CH = 1
    CH_EXPR = 2
    PARAM_SET = 3
    SUSTAIN = 4
    SEEK_FLUSH = 5


DSPLAB_EVT_NOTE_ON_CH = int(ScheduledEventKind.NOTE_ON_CH)
DSPLAB_EVT_NOTE_OFF_CH = int(ScheduledEventKind.NOTE_OFF_CH)
DSPLAB_EVT_CH_EXPR = int(ScheduledEventKind.CH_EXPR)
DSPLAB_EVT_PARAM_SET = int(ScheduledEventKind.PARAM_SET)
DSPLAB_EVT_SUSTAIN = int(ScheduledEventKind.SUSTAIN)
DSPLAB_EVT_SEEK_FLUSH = int(ScheduledEventKind.SEEK_FLUSH)


class FxBypassBit(IntEnum):
    CHORUS = 1 << 0
    PHASER = 1 << 1
    COMP_LIMITER = 1 << 2
    FDN_REVERB = 1 << 3


class DspLabScheduledEvent(ctypes.Structure):
    """ctypes layout matching `dsplab_scheduled_event_t` across C++20 and Rust FFI."""

    _fields_ = [
        ("frame_offset", ctypes.c_size_t),
        ("kind", ctypes.c_uint8),
        ("channel", ctypes.c_uint8),
        ("int_arg", ctypes.c_int32),
        ("f0", ctypes.c_float),
        ("f1", ctypes.c_float),
        ("f2", ctypes.c_float),
    ]


class DspLabPresetSnapshot(ctypes.Structure):
    """ctypes layout matching `dsplab_preset_snapshot_t` (`float values[20]`)."""

    _fields_ = [
        ("values", ctypes.c_float * 20),
    ]


def _bind_wave6_signatures(lib: ctypes.CDLL) -> None:
    """Bind all 11 Wave 6 C-ABI symbols (plus base synth/fx lifecycle signatures) on `lib`."""
    # 1-2. Closed-form E3 parameter mappings
    lib.dsplab_param_norm_to_phys.argtypes = [ctypes.c_uint32, ctypes.c_float]
    lib.dsplab_param_norm_to_phys.restype = ctypes.c_float

    lib.dsplab_param_phys_to_norm.argtypes = [ctypes.c_uint32, ctypes.c_float]
    lib.dsplab_param_phys_to_norm.restype = ctypes.c_float

    # 3. Synth parameter readback
    lib.dsplab_synth_get_param.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    lib.dsplab_synth_get_param.restype = ctypes.c_float

    # 4-6. MPE member-channel note & expression methods
    lib.dsplab_synth_note_on_ch.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint8,
        ctypes.c_int32,
        ctypes.c_float,
    ]
    lib.dsplab_synth_note_on_ch.restype = None

    lib.dsplab_synth_note_off_ch.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint8,
        ctypes.c_int32,
    ]
    lib.dsplab_synth_note_off_ch.restype = None

    lib.dsplab_synth_set_ch_expression.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint8,
        ctypes.c_float,
        ctypes.c_float,
        ctypes.c_float,
    ]
    lib.dsplab_synth_set_ch_expression.restype = None

    # 7. Sample-accurate sub-block event renderer
    lib.dsplab_synth_render_events.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(DspLabScheduledEvent),
        ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_size_t,
    ]
    lib.dsplab_synth_render_events.restype = ctypes.c_int32

    # 8-9. Relocatable preset snapshot export / import
    lib.dsplab_synth_export_snapshot.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(DspLabPresetSnapshot),
    ]
    lib.dsplab_synth_export_snapshot.restype = ctypes.c_int32

    lib.dsplab_synth_import_snapshot.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(DspLabPresetSnapshot),
    ]
    lib.dsplab_synth_import_snapshot.restype = ctypes.c_int32

    # 10-11. Dynamic 2-in/2-out FX topology bypass mask
    lib.dsplab_fx_set_bypass_mask.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    lib.dsplab_fx_set_bypass_mask.restype = None

    lib.dsplab_fx_get_bypass_mask.argtypes = [ctypes.c_void_p]
    lib.dsplab_fx_get_bypass_mask.restype = ctypes.c_uint32

    # Base synth / fx lifecycle symbols if present on the same handle
    if hasattr(lib, "dsplab_synth_create"):
        lib.dsplab_synth_create.argtypes = [ctypes.c_double, ctypes.c_size_t]
        lib.dsplab_synth_create.restype = ctypes.c_void_p
        lib.dsplab_synth_destroy.argtypes = [ctypes.c_void_p]
        lib.dsplab_synth_destroy.restype = None
        lib.dsplab_synth_reset.argtypes = [ctypes.c_void_p]
        lib.dsplab_synth_reset.restype = None
        lib.dsplab_synth_set_param.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_float]
        lib.dsplab_synth_set_param.restype = None
        lib.dsplab_synth_process.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float),
            ctypes.c_size_t,
        ]
        lib.dsplab_synth_process.restype = None

    if hasattr(lib, "dsplab_fx_create"):
        lib.dsplab_fx_create.argtypes = [ctypes.c_double, ctypes.c_size_t]
        lib.dsplab_fx_create.restype = ctypes.c_void_p
        lib.dsplab_fx_destroy.argtypes = [ctypes.c_void_p]
        lib.dsplab_fx_destroy.restype = None
        lib.dsplab_fx_reset.argtypes = [ctypes.c_void_p]
        lib.dsplab_fx_reset.restype = None
        lib.dsplab_fx_set_param.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_float]
        lib.dsplab_fx_set_param.restype = None
        lib.dsplab_fx_latency_samples.argtypes = [ctypes.c_void_p]
        lib.dsplab_fx_latency_samples.restype = ctypes.c_size_t
        lib.dsplab_fx_tail_samples.argtypes = [ctypes.c_void_p]
        lib.dsplab_fx_tail_samples.restype = ctypes.c_size_t


def load_wave6_lib(
    backend: BackendName = "rust",
    lib_path: str | Path | None = None,
) -> tuple[ctypes.CDLL, Path]:
    """Load and bind all 11 Wave 6 C-ABI symbols for `backend` ('rust' or 'cpp')."""
    b = _validate_backend(backend)
    resolved = Path(lib_path) if lib_path is not None else _find_library(b, _repo_root())
    lib = ctypes.CDLL(str(resolved))

    missing = [sym for sym in WAVE6_SYMBOLS if not hasattr(lib, sym)]
    if missing:
        raise RuntimeError(
            f"Shared library {resolved} ({b}) is missing Wave 6 C-ABI symbols: {missing}"
        )

    _bind_wave6_signatures(lib)
    return lib, resolved


def _ensure_engine_wave6_bound(engine: PolySynthEngine | StereoFxEngine) -> ctypes.CDLL:
    lib = engine._lib
    missing = [sym for sym in WAVE6_SYMBOLS if not hasattr(lib, sym)]
    if missing:
        raise RuntimeError(
            f"Shared library {engine.lib_path} ({engine.backend}) is missing Wave 6 symbols: {missing}"
        )
    if not getattr(lib, "_wave6_bound", False):
        _bind_wave6_signatures(lib)
        setattr(lib, "_wave6_bound", True)
    return lib


def param_norm_to_phys(
    param_id: int | ParamId,
    norm: float,
    backend: BackendName = "rust",
    lib: ctypes.CDLL | None = None,
) -> float:
    """Evaluate closed-form `dsplab_param_norm_to_phys(param_id, norm)` (`E3`)."""
    cdll = lib if lib is not None else load_wave6_lib(backend)[0]
    return float(cdll.dsplab_param_norm_to_phys(ctypes.c_uint32(int(param_id)), ctypes.c_float(float(norm))))


def param_phys_to_norm(
    param_id: int | ParamId,
    phys: float,
    backend: BackendName = "rust",
    lib: ctypes.CDLL | None = None,
) -> float:
    """Evaluate closed-form `dsplab_param_phys_to_norm(param_id, phys)` (`E3`)."""
    cdll = lib if lib is not None else load_wave6_lib(backend)[0]
    return float(cdll.dsplab_param_phys_to_norm(ctypes.c_uint32(int(param_id)), ctypes.c_float(float(phys))))


def synth_get_param(synth: PolySynthEngine, param_id: int | ParamId) -> float:
    """Read exact current physical parameter value via `dsplab_synth_get_param` (`E3`)."""
    lib = _ensure_engine_wave6_bound(synth)
    return float(lib.dsplab_synth_get_param(synth._handle, ctypes.c_uint32(int(param_id))))


def synth_note_on_ch(
    synth: PolySynthEngine,
    channel: int,
    midi_note: int,
    velocity: float = 0.8,
) -> None:
    """Trigger channel-scoped MPE note-on via `dsplab_synth_note_on_ch` (`E5`)."""
    lib = _ensure_engine_wave6_bound(synth)
    lib.dsplab_synth_note_on_ch(
        synth._handle,
        ctypes.c_uint8(int(channel) & 0xFF),
        ctypes.c_int32(int(midi_note)),
        ctypes.c_float(float(velocity)),
    )


def synth_note_off_ch(
    synth: PolySynthEngine,
    channel: int,
    midi_note: int,
) -> None:
    """Trigger channel-scoped MPE note-off via `dsplab_synth_note_off_ch` (`E5`)."""
    lib = _ensure_engine_wave6_bound(synth)
    lib.dsplab_synth_note_off_ch(
        synth._handle,
        ctypes.c_uint8(int(channel) & 0xFF),
        ctypes.c_int32(int(midi_note)),
    )


def synth_set_ch_expression(
    synth: PolySynthEngine,
    channel: int,
    pitch_bend_norm: float = 0.0,
    timbre: float = 0.0,
    pressure: float = 0.0,
) -> None:
    """Update MPE member-channel expression via `dsplab_synth_set_ch_expression` (`E5`)."""
    lib = _ensure_engine_wave6_bound(synth)
    lib.dsplab_synth_set_ch_expression(
        synth._handle,
        ctypes.c_uint8(int(channel) & 0xFF),
        ctypes.c_float(float(pitch_bend_norm)),
        ctypes.c_float(float(timbre)),
        ctypes.c_float(float(pressure)),
    )


def synth_render_events(
    synth: PolySynthEngine,
    events: Sequence[DspLabScheduledEvent],
    total_frames: int,
) -> tuple[array.array, array.array]:
    """Render `total_frames` with sample-accurate sub-block dispatch via `dsplab_synth_render_events` (`E4`)."""
    if isinstance(total_frames, bool) or not isinstance(total_frames, int) or total_frames < 0:
        raise ValueError(f"total_frames must be a non-negative integer, got {total_frames!r}")
    if total_frames == 0:
        return array.array("f"), array.array("f")

    lib = _ensure_engine_wave6_bound(synth)
    num_events = len(events)
    if num_events > 0:
        c_arr_type = DspLabScheduledEvent * num_events
        c_events = c_arr_type(*events)
    else:
        # Keep non-null aligned pointer even when num_events == 0 for strict Rust slice safety.
        c_arr_type = DspLabScheduledEvent * 1
        c_events = c_arr_type()

    out_l = array.array("f", [0.0]) * total_frames
    out_r = array.array("f", [0.0]) * total_frames
    ev_ptr = ctypes.cast(c_events, ctypes.POINTER(DspLabScheduledEvent))

    rc = int(
        lib.dsplab_synth_render_events(
            synth._handle,
            ev_ptr,
            ctypes.c_size_t(num_events),
            _f32_ptr(out_l),
            _f32_ptr(out_r),
            ctypes.c_size_t(total_frames),
        )
    )
    if rc != 0:
        raise RuntimeError(f"dsplab_synth_render_events failed with error code {rc}")
    return out_l, out_r


def synth_export_snapshot(synth: PolySynthEngine) -> DspLabPresetSnapshot:
    """Export lossless 20-float `DspLabPresetSnapshot` via `dsplab_synth_export_snapshot` (`E6`)."""
    lib = _ensure_engine_wave6_bound(synth)
    snap = DspLabPresetSnapshot()
    rc = int(lib.dsplab_synth_export_snapshot(synth._handle, ctypes.byref(snap)))
    if rc != 0:
        raise RuntimeError(f"dsplab_synth_export_snapshot failed with error code {rc}")
    return snap


def synth_import_snapshot(synth: PolySynthEngine, snap: DspLabPresetSnapshot) -> None:
    """Import 20-float `DspLabPresetSnapshot` via `dsplab_synth_import_snapshot` (`E6`)."""
    lib = _ensure_engine_wave6_bound(synth)
    rc = int(lib.dsplab_synth_import_snapshot(synth._handle, ctypes.byref(snap)))
    if rc != 0:
        raise RuntimeError(f"dsplab_synth_import_snapshot failed with error code {rc}")


def snapshot_to_preset_dict(
    snap: DspLabPresetSnapshot,
    name: str = "Exported Glass-Box Patch",
) -> dict[str, Any]:
    """Convert `DspLabPresetSnapshot` into a machine-independent `dsplab.preset/v1` JSON dict (`E6`)."""
    int_params = {ParamId.WAVEFORM, ParamId.FILTER_TYPE, ParamId.UNISON_VOICES}
    params_obj: dict[str, int | float] = {}
    for key, pid in _CANONICAL_PARAM_KEYS:
        raw_val = float(snap.values[int(pid)])
        if pid in int_params:
            params_obj[key] = int(round(raw_val))
        else:
            # float32 round-trip safe decimal representation via single-precision hex/float
            params_obj[key] = raw_val
    return {
        "schema": "dsplab.preset/v1",
        "name": str(name),
        "params": params_obj,
    }


def preset_dict_to_snapshot(
    preset: Mapping[str, Any],
    base_snapshot: DspLabPresetSnapshot | None = None,
) -> DspLabPresetSnapshot:
    """Convert a `dsplab.preset/v1` JSON dict into a `DspLabPresetSnapshot` (`E6`)."""
    if preset.get("schema") != "dsplab.preset/v1":
        raise ValueError(f"Expected schema 'dsplab.preset/v1', got {preset.get('schema')!r}")
    params = preset.get("params")
    if not isinstance(params, Mapping):
        raise ValueError("Preset object missing 'params' mapping")

    snap = DspLabPresetSnapshot()
    if base_snapshot is not None:
        for i in range(20):
            snap.values[i] = float(base_snapshot.values[i])
    else:
        # Canonical SynthParams defaults matching C++20 and Rust PolySynth
        defaults: dict[ParamId, float] = {
            ParamId.WAVEFORM: 1.0,
            ParamId.CUTOFF_HZ: 1800.0,
            ParamId.RESONANCE_Q: 1.5,
            ParamId.ATTACK_SEC: 0.01,
            ParamId.DECAY_SEC: 0.18,
            ParamId.SUSTAIN_LEVEL: 0.65,
            ParamId.RELEASE_SEC: 0.30,
            ParamId.DELAY_TIME_SEC: 0.28,
            ParamId.DELAY_FEEDBACK: 0.35,
            ParamId.DELAY_MIX: 0.25,
            ParamId.MASTER_GAIN: 0.35,
            ParamId.FILTER_ENV_AMT: 0.45,
            ParamId.LFO_RATE_HZ: 1.8,
            ParamId.LFO_DEPTH: 0.15,
            ParamId.DRIVE: 1.5,
            ParamId.FILTER_TYPE: 0.0,
            ParamId.UNISON_VOICES: 1.0,
            ParamId.UNISON_DETUNE_CENTS: 12.0,
            ParamId.PITCH_BEND_RANGE_SEMIS: 48.0,
        }
        for pid, dval in defaults.items():
            snap.values[int(pid)] = dval

    for key, raw_value in params.items():
        pid = PRESET_PARAM_MAP.get(str(key))
        if pid is not None:
            snap.values[int(pid)] = ctypes.c_float(_coerce_param_value(pid, raw_value)).value
    return snap


def fx_set_bypass_mask(fx: StereoFxEngine, bypass_mask: int) -> None:
    """Set dynamic 2-in/2-out FX topology bypass mask via `dsplab_fx_set_bypass_mask` (`E7`)."""
    lib = _ensure_engine_wave6_bound(fx)
    lib.dsplab_fx_set_bypass_mask(fx._handle, ctypes.c_uint32(int(bypass_mask) & 0xFFFFFFFF))


def fx_get_bypass_mask(fx: StereoFxEngine) -> int:
    """Read current FX bypass mask via `dsplab_fx_get_bypass_mask` (`E7`)."""
    lib = _ensure_engine_wave6_bound(fx)
    return int(lib.dsplab_fx_get_bypass_mask(fx._handle))


def _to_fraction(value: Fraction | int | float | str, *, field_name: str = "value") -> Fraction:
    if isinstance(value, bool):
        raise ValueError(f"{field_name} must be a rational or numeric value, got bool")
    if isinstance(value, Fraction):
        return value
    if isinstance(value, int):
        return Fraction(value, 1)
    if isinstance(value, str):
        return Fraction(value)
    if isinstance(value, float):
        if not math.isfinite(value):
            raise ValueError(f"{field_name} must be finite, got {value!r}")
        return Fraction(value).limit_denominator(10_000_000)
    raise TypeError(f"Unsupported type for {field_name}: {type(value).__name__}")


def _normalize_tempo_map(
    tempo_map: Sequence[tuple[Fraction | int | float, Fraction | int | float]],
) -> list[tuple[Fraction, Fraction]]:
    if not tempo_map:
        raise ValueError("tempo_map must contain at least one (start_qn, bpm) entry")

    parsed: list[tuple[Fraction, Fraction]] = []
    for entry in tempo_map:
        if len(entry) != 2:
            raise ValueError(f"Invalid tempo_map entry {entry!r}; expected (start_qn, bpm)")
        raw_qn, raw_bpm = entry
        qn_f = _to_fraction(raw_qn, field_name="tempo_map.start_qn")
        bpm_f = _to_fraction(raw_bpm, field_name="tempo_map.bpm")
        if qn_f < 0:
            raise ValueError(f"tempo_map start_qn must be >= 0, got {qn_f}")
        if bpm_f <= 0:
            raise ValueError(f"tempo_map bpm must be > 0, got {bpm_f}")
        parsed.append((qn_f, bpm_f))

    # Stable sort by start_qn; collapse duplicate start_qn keeping the last entry at that beat.
    parsed.sort(key=lambda item: item[0])
    collapsed: list[tuple[Fraction, Fraction]] = []
    for qn_f, bpm_f in parsed:
        if collapsed and collapsed[-1][0] == qn_f:
            collapsed[-1] = (qn_f, bpm_f)
        else:
            collapsed.append((qn_f, bpm_f))

    # If earliest tempo entry starts after beat 0, extend initial tempo back to beat 0.
    if collapsed[0][0] > 0:
        collapsed.insert(0, (Fraction(0, 1), collapsed[0][1]))
    return collapsed


def qn_to_frame(
    qn: Fraction | float,
    tempo_map: list[tuple[Fraction | float, float]] | Sequence[tuple[Fraction | int | float, float]],
    sample_rate: int,
) -> int:
    """Convert rational quarter-note coordinate `qn` to exact sample frame index.

    Integrates piecewise step-tempo segments `[seg_start_qn, seg_end_qn)` entirely in
    exact `fractions.Fraction` arithmetic (`60 / bpm` seconds per quarter note) before
    multiplying by `sample_rate`, eliminating floating-point accumulation drift.
    """
    if isinstance(sample_rate, bool) or not isinstance(sample_rate, int) or sample_rate <= 0:
        raise ValueError(f"sample_rate must be a positive integer, got {sample_rate!r}")

    target_qn = _to_fraction(qn, field_name="qn")
    if target_qn < 0:
        raise ValueError(f"qn must be non-negative, got {target_qn}")
    if target_qn == 0:
        _normalize_tempo_map(tempo_map)
        return 0

    segments = _normalize_tempo_map(tempo_map)
    elapsed_sec = Fraction(0, 1)
    sixty = Fraction(60, 1)

    for idx, (seg_start, seg_bpm) in enumerate(segments):
        if target_qn <= seg_start:
            break
        has_next = (idx + 1) < len(segments)
        seg_end = segments[idx + 1][0] if has_next else target_qn
        span_end = min(target_qn, seg_end) if has_next else target_qn
        if span_end > seg_start:
            delta_qn = span_end - seg_start
            elapsed_sec += (delta_qn * sixty) / seg_bpm

    exact_frame = elapsed_sec * Fraction(sample_rate, 1)
    return int(round(exact_frame))


def _resolve_param_id_any(raw_param: int | str | ParamId) -> ParamId:
    if isinstance(raw_param, ParamId):
        return raw_param
    if isinstance(raw_param, int) and not isinstance(raw_param, bool):
        return ParamId(raw_param)
    if isinstance(raw_param, str):
        key = raw_param.strip().lower()
        if key in PRESET_PARAM_MAP:
            return PRESET_PARAM_MAP[key]
    raise KeyError(f"Unknown synth parameter identifier: {raw_param!r}")


def _normalize_velocity(raw_vel: Any, default: float = 0.8) -> float:
    if raw_vel is None:
        return default
    v = float(raw_vel)
    if not math.isfinite(v):
        raise ValueError(f"velocity must be finite, got {raw_vel!r}")
    if v > 1.0:
        return max(0.0, min(1.0, v / 127.0))
    return max(0.0, min(1.0, v))


def _event_sort_priority(kind: int) -> int:
    """Deterministic intra-frame priority when multiple high-level events land on the same frame:
    SeekFlush -> NoteOffCh -> Sustain -> ParamSet -> NoteOnCh -> ChExpr.
    """
    if kind == DSPLAB_EVT_SEEK_FLUSH:
        return 0
    if kind == DSPLAB_EVT_NOTE_OFF_CH:
        return 1
    if kind == DSPLAB_EVT_SUSTAIN:
        return 2
    if kind == DSPLAB_EVT_PARAM_SET:
        return 3
    if kind == DSPLAB_EVT_NOTE_ON_CH:
        return 4
    if kind == DSPLAB_EVT_CH_EXPR:
        return 5
    return 6


def make_scheduled_event(
    frame_offset: int,
    kind: int | ScheduledEventKind,
    *,
    channel: int = 0,
    int_arg: int = 0,
    f0: float = 0.0,
    f1: float = 0.0,
    f2: float = 0.0,
) -> DspLabScheduledEvent:
    """Construct a `DspLabScheduledEvent` with validated integer/float fields."""
    if frame_offset < 0:
        raise ValueError(f"frame_offset must be >= 0, got {frame_offset}")
    return DspLabScheduledEvent(
        frame_offset=int(frame_offset),
        kind=int(kind) & 0xFF,
        channel=int(channel) & 0xFF,
        int_arg=int(int_arg),
        f0=float(f0),
        f1=float(f1),
        f2=float(f2),
    )


def _compile_scheduled_events(
    notes_or_events: Sequence[Any],
    tempo_map: Sequence[tuple[Fraction | int | float, float]],
    sample_rate: int,
    total_frames: int,
    lib: ctypes.CDLL,
) -> list[DspLabScheduledEvent]:
    """Compile rational note/MPE/automation/sustain descriptors or raw events into sorted C events."""
    norm_tempo = _normalize_tempo_map(tempo_map)
    staged: list[tuple[int, int, int, DspLabScheduledEvent]] = []
    seq = 0

    def push_evt(evt: DspLabScheduledEvent, *, preserve_raw_priority: bool = False) -> None:
        nonlocal seq
        clamped_frame = max(0, min(total_frames, int(evt.frame_offset)))
        cloned = DspLabScheduledEvent(
            frame_offset=clamped_frame,
            kind=int(evt.kind),
            channel=int(evt.channel),
            int_arg=int(evt.int_arg),
            f0=float(evt.f0),
            f1=float(evt.f1),
            f2=float(evt.f2),
        )
        prio = 0 if preserve_raw_priority else _event_sort_priority(int(evt.kind))
        staged.append((clamped_frame, prio, seq, cloned))
        seq += 1

    for item in notes_or_events:
        if isinstance(item, DspLabScheduledEvent):
            push_evt(item, preserve_raw_priority=True)
            continue

        if isinstance(item, (tuple, list)):
            # Tuple shorthand: (start_qn, duration_qn, note[, velocity[, channel]])
            if len(item) < 3 or len(item) > 5:
                raise ValueError(
                    f"Note tuple must be (start_qn, duration_qn, note[, velocity[, channel]]), got {item!r}"
                )
            s_qn = _to_fraction(item[0], field_name="start_qn")
            d_qn = _to_fraction(item[1], field_name="duration_qn")
            if d_qn <= 0:
                raise ValueError(f"duration_qn must be > 0, got {d_qn}")
            midi_note = int(item[2])
            vel = _normalize_velocity(item[3] if len(item) >= 4 else 0.8)
            ch = int(item[4]) if len(item) >= 5 else 0
            on_frame = qn_to_frame(s_qn, norm_tempo, sample_rate)
            off_frame = qn_to_frame(s_qn + d_qn, norm_tempo, sample_rate)
            push_evt(
                make_scheduled_event(
                    on_frame, DSPLAB_EVT_NOTE_ON_CH, channel=ch, int_arg=midi_note, f0=vel
                )
            )
            push_evt(
                make_scheduled_event(
                    off_frame, DSPLAB_EVT_NOTE_OFF_CH, channel=ch, int_arg=midi_note
                )
            )
            continue

        if not isinstance(item, Mapping):
            raise TypeError(f"Unsupported event entry in notes_or_events: {item!r}")

        kind_raw = item.get("kind")
        if kind_raw is not None:
            kind_str = str(kind_raw).strip().lower() if isinstance(kind_raw, str) else None
            if "frame_offset" in item:
                ev_frame = int(item["frame_offset"])
            else:
                ev_qn = item.get("qn", item.get("start_qn", 0))
                ev_frame = qn_to_frame(ev_qn, norm_tempo, sample_rate)

            if kind_raw == DSPLAB_EVT_SUSTAIN or kind_str in ("sustain", "cc64"):
                down_val = item.get("down", item.get("pedal_down", item.get("value", True)))
                push_evt(
                    make_scheduled_event(
                        ev_frame,
                        DSPLAB_EVT_SUSTAIN,
                        channel=int(item.get("channel", 0)),
                        int_arg=1 if bool(down_val) else 0,
                    )
                )
                continue

            if kind_raw == DSPLAB_EVT_SEEK_FLUSH or kind_str in ("seek_flush", "seek", "loop_flush"):
                push_evt(make_scheduled_event(ev_frame, DSPLAB_EVT_SEEK_FLUSH))
                continue

            if kind_raw == DSPLAB_EVT_CH_EXPR or kind_str in ("ch_expr", "expression", "mpe_expr"):
                ch = int(item.get("channel", 0))
                pb = float(item.get("pitch_bend_norm", 0.0))
                timbre = float(item.get("timbre", 0.0))
                pressure = float(item.get("pressure", 0.0))
                push_evt(
                    make_scheduled_event(
                        ev_frame,
                        DSPLAB_EVT_CH_EXPR,
                        channel=ch,
                        f0=pb,
                        f1=timbre,
                        f2=pressure,
                    )
                )
                continue

            if kind_raw == DSPLAB_EVT_PARAM_SET or kind_str in ("param", "param_set", "automation"):
                pid = _resolve_param_id_any(item["param"])
                if "norm" in item and "value" not in item:
                    phys_val = param_norm_to_phys(pid, float(item["norm"]), lib=lib)
                else:
                    phys_val = _coerce_param_value(pid, item["value"])
                push_evt(
                    make_scheduled_event(
                        ev_frame,
                        DSPLAB_EVT_PARAM_SET,
                        int_arg=int(pid),
                        f0=phys_val,
                    )
                )
                continue

            if kind_str == "automation_curve":
                pid = _resolve_param_id_any(item["param"])
                s_qn = _to_fraction(item.get("start_qn", 0), field_name="start_qn")
                e_qn = _to_fraction(item["end_qn"], field_name="end_qn")
                values = list(item["values"])
                if not values:
                    raise ValueError("automation_curve 'values' must not be empty")
                is_norm = bool(item.get("normalized", False))
                n_pts = len(values)
                for idx, v in enumerate(values):
                    if n_pts == 1:
                        pt_qn = s_qn
                    else:
                        pt_qn = s_qn + (e_qn - s_qn) * Fraction(idx, n_pts - 1)
                    pt_frame = qn_to_frame(pt_qn, norm_tempo, sample_rate)
                    phys_v = (
                        param_norm_to_phys(pid, float(v), lib=lib)
                        if is_norm
                        else _coerce_param_value(pid, v)
                    )
                    push_evt(
                        make_scheduled_event(
                            pt_frame,
                            DSPLAB_EVT_PARAM_SET,
                            int_arg=int(pid),
                            f0=phys_v,
                        )
                    )
                continue

            if kind_raw == DSPLAB_EVT_NOTE_ON_CH or kind_str in ("note_on", "note_on_ch", "on"):
                midi_note = int(item.get("note", item.get("midi_note", item.get("int_arg", 60))))
                vel = _normalize_velocity(item.get("velocity", item.get("f0", 0.8)))
                ch = int(item.get("channel", 0))
                push_evt(
                    make_scheduled_event(
                        ev_frame, DSPLAB_EVT_NOTE_ON_CH, channel=ch, int_arg=midi_note, f0=vel
                    )
                )
                continue

            if kind_raw == DSPLAB_EVT_NOTE_OFF_CH or kind_str in ("note_off", "note_off_ch", "off"):
                midi_note = int(item.get("note", item.get("midi_note", item.get("int_arg", 60))))
                ch = int(item.get("channel", 0))
                push_evt(
                    make_scheduled_event(
                        ev_frame, DSPLAB_EVT_NOTE_OFF_CH, channel=ch, int_arg=midi_note
                    )
                )
                continue

            raise ValueError(f"Unsupported event kind in notes_or_events: {kind_raw!r}")

        # High-level note dictionary:
        # {"note": 60, "start_qn": 0, "duration_qn": 2, "velocity": 0.8, "channel": 2,
        #  "pitch_bend_norm": 0.25, "timbre": 0.0, "pressure": 0.0, "expression_events": [...]}
        raw_note = item.get("note", item.get("midi_note", item.get("pitch")))
        if raw_note is None:
            raise ValueError(f"Note dictionary missing 'note'/'midi_note'/'pitch': {item!r}")
        midi_note = int(raw_note)
        s_qn = _to_fraction(item.get("start_qn", item.get("qn", 0)), field_name="start_qn")
        if "duration_qn" in item or "dur_qn" in item or "length_qn" in item:
            raw_dur = item.get("duration_qn", item.get("dur_qn", item.get("length_qn")))
            d_qn = _to_fraction(raw_dur, field_name="duration_qn")
            if d_qn <= 0:
                raise ValueError(f"duration_qn must be > 0, got {d_qn}")
            e_qn = s_qn + d_qn
        elif "end_qn" in item:
            e_qn = _to_fraction(item["end_qn"], field_name="end_qn")
            if e_qn <= s_qn:
                raise ValueError(f"end_qn ({e_qn}) must be > start_qn ({s_qn})")
        else:
            raise ValueError(f"Note dictionary requires 'duration_qn' or 'end_qn': {item!r}")

        ch = int(item.get("channel", 0))
        vel = _normalize_velocity(item.get("velocity", 0.8))
        on_frame = qn_to_frame(s_qn, norm_tempo, sample_rate)
        off_frame = qn_to_frame(e_qn, norm_tempo, sample_rate)

        push_evt(
            make_scheduled_event(
                on_frame, DSPLAB_EVT_NOTE_ON_CH, channel=ch, int_arg=midi_note, f0=vel
            )
        )

        has_inline_expr = any(
            k in item for k in ("pitch_bend_norm", "timbre", "pressure")
        )
        if has_inline_expr:
            push_evt(
                make_scheduled_event(
                    on_frame,
                    DSPLAB_EVT_CH_EXPR,
                    channel=ch,
                    f0=float(item.get("pitch_bend_norm", 0.0)),
                    f1=float(item.get("timbre", 0.0)),
                    f2=float(item.get("pressure", 0.0)),
                )
            )

        expr_curve = item.get("expression_events", item.get("mpe_curve"))
        if expr_curve:
            for pt in expr_curve:
                pt_qn = _to_fraction(pt.get("qn", s_qn), field_name="expression.qn")
                pt_frame = qn_to_frame(pt_qn, norm_tempo, sample_rate)
                push_evt(
                    make_scheduled_event(
                        pt_frame,
                        DSPLAB_EVT_CH_EXPR,
                        channel=ch,
                        f0=float(pt.get("pitch_bend_norm", item.get("pitch_bend_norm", 0.0))),
                        f1=float(pt.get("timbre", item.get("timbre", 0.0))),
                        f2=float(pt.get("pressure", item.get("pressure", 0.0))),
                    )
                )

        push_evt(
            make_scheduled_event(
                off_frame, DSPLAB_EVT_NOTE_OFF_CH, channel=ch, int_arg=midi_note
            )
        )

    staged.sort(key=lambda entry: (entry[0], entry[1], entry[2]))
    return [entry[3] for entry in staged]


def _render_pad_zone_bus(
    pad_zones: Sequence[Mapping[str, Any]] | Mapping[int, Mapping[str, Any]],
    pad_triggers: Sequence[Any],
    tempo_map: Sequence[tuple[Fraction | int | float, float]],
    sample_rate: int,
    total_frames: int,
    backend: BackendName,
) -> tuple[array.array, array.array, int, int]:
    """Render frame-accurate `SampleZonePlayer` pad-kit triggers over `[0, total_frames)`."""
    zone_specs: list[Mapping[str, Any]] = []
    if isinstance(pad_zones, Mapping):
        for k, spec in pad_zones.items():
            merged = dict(spec)
            merged.setdefault("midi_key", int(k))
            zone_specs.append(merged)
    else:
        zone_specs = list(pad_zones)

    norm_tempo = _normalize_tempo_map(tempo_map)
    trig_events: list[tuple[int, int, int, int, float]] = []
    seq = 0

    for trig in pad_triggers:
        if isinstance(trig, (tuple, list)):
            if len(trig) < 2 or len(trig) > 3:
                raise ValueError(
                    f"Pad trigger tuple must be (start_qn, midi_key[, velocity]), got {trig!r}"
                )
            t_frame = qn_to_frame(trig[0], norm_tempo, sample_rate)
            key = int(trig[1])
            vel = _normalize_velocity(trig[2] if len(trig) == 3 else 0.8)
            trig_events.append((max(0, min(total_frames, t_frame)), 1, seq, key, vel))
            seq += 1
            continue

        if not isinstance(trig, Mapping):
            raise TypeError(f"Unsupported pad_triggers entry: {trig!r}")

        raw_key = trig.get("midi_key", trig.get("key", trig.get("note")))
        if raw_key is None:
            raise ValueError(f"Pad trigger dict missing 'midi_key'/'key'/'note': {trig!r}")
        key = int(raw_key)
        vel = _normalize_velocity(trig.get("velocity", 0.8))

        if "frame_offset" in trig:
            on_frame = int(trig["frame_offset"])
        else:
            s_qn = trig.get("start_qn", trig.get("qn", 0))
            on_frame = qn_to_frame(s_qn, norm_tempo, sample_rate)

        trig_events.append((max(0, min(total_frames, on_frame)), 1, seq, key, vel))
        seq += 1

        if "duration_qn" in trig and trig["duration_qn"] is not None:
            s_qn_f = _to_fraction(trig.get("start_qn", trig.get("qn", 0)), field_name="start_qn")
            d_qn_f = _to_fraction(trig["duration_qn"], field_name="duration_qn")
            off_frame = qn_to_frame(s_qn_f + d_qn_f, norm_tempo, sample_rate)
            trig_events.append((max(0, min(total_frames, off_frame)), 0, seq, key, 0.0))
            seq += 1

    # Priority 0 = note_off before 1 = note_on on the exact same frame
    trig_events.sort(key=lambda item: (item[0], item[1], item[2]))

    with SampleZonePlayer(
        sample_rate=float(sample_rate), max_block_size=512, backend=backend
    ) as sampler:
        for z in zone_specs:
            raw_key = z.get("midi_key", z.get("key", z.get("note")))
            if raw_key is None:
                raise ValueError(f"pad_zones entry missing 'midi_key'/'key'/'note': {z!r}")
            midi_key = int(raw_key)

            if "wav_path" in z and z["wav_path"] is not None:
                pcm_l, pcm_r, wav_sr = _read_wav_stereo_f32(Path(z["wav_path"]))
                if wav_sr != sample_rate:
                    raise ValueError(
                        f"Pad zone WAV {z['wav_path']} sample_rate={wav_sr} does not match "
                        f"render sample_rate={sample_rate} (zero implicit resampling)"
                    )
            elif "pcm" in z and z["pcm"] is not None:
                pcm_l = z["pcm"]
                pcm_r = z["pcm"]
            else:
                if "pcm_l" not in z or "pcm_r" not in z:
                    raise ValueError(
                        f"pad_zones entry for key {midi_key} requires ('pcm_l', 'pcm_r'), 'pcm', or 'wav_path'"
                    )
                pcm_l = z["pcm_l"]
                pcm_r = z["pcm_r"]

            start_f = int(z.get("start_frame", 0))
            end_f = int(z.get("end_frame", len(pcm_l)))
            sampler.load_zone(
                midi_key=midi_key,
                pcm_l=pcm_l,
                pcm_r=pcm_r,
                start_frame=start_f,
                end_frame=end_f,
                one_shot=bool(z.get("one_shot", True)),
                choke_group=int(z.get("choke_group", 0)),
                velocity_sensitivity=float(z.get("velocity_sensitivity", 0.0)),
                fade_in_frames=int(z.get("fade_in_frames", 0)),
                fade_out_frames=int(z.get("fade_out_frames", 0)),
            )

        out_l = array.array("f")
        out_r = array.array("f")
        cursor = 0
        ev_idx = 0
        n_ev = len(trig_events)

        while cursor < total_frames:
            while ev_idx < n_ev and trig_events[ev_idx][0] <= cursor:
                _, is_on, _, key, vel = trig_events[ev_idx]
                if is_on == 1:
                    sampler.note_on(key, vel)
                else:
                    sampler.note_off(key)
                ev_idx += 1

            next_frame = trig_events[ev_idx][0] if ev_idx < n_ev else total_frames
            seg_len = min(total_frames, next_frame) - cursor
            if seg_len > 0:
                seg_l, seg_r = sampler.process(seg_len)
                out_l.extend(seg_l)
                out_r.extend(seg_r)
                cursor += seg_len

        # Dispatch any trailing events clamped at total_frames (zero remaining frames)
        return out_l, out_r, len(zone_specs), n_ev


def midi_reference_render_wav(
    output_path: str | Path,
    notes_or_events: Sequence[Any],
    *,
    tempo_map: list[tuple[Fraction | float, float]] | Sequence[tuple[Fraction | int | float, float]] = (
        (0, 120.0),
    ),
    body_beats: Fraction | float,
    tail_sec: float = 1.0,
    sample_rate: int = 48_000,
    preset_path: str | Path | None = None,
    pad_zones: Sequence[Mapping[str, Any]] | Mapping[int, Mapping[str, Any]] | None = None,
    pad_triggers: Sequence[Any] | None = None,
    backend: BackendName = "rust",
) -> dict[str, Any]:
    """Render deterministic multi-timbral synth + optional pad-kit audio to a sealed 16-bit PCM WAV.

    Enforces Pocket's `dsplab_reference/v1` contract:
    - Refuses any pre-existing `output_path` (`FileExistsError`), with zero hidden normalization or fades.
    - Maps rational `start_qn` / `duration_qn` coordinates via `qn_to_frame` piecewise step-tempo integration.
    - Dispatches sample-accurate MPE, parameter automation, `CC64` sustain, and `SeekFlush` events via
      `dsplab_synth_render_events` over `total_frames = body_frames + tail_frames`.
    - Optionally mixes a `SampleZonePlayer` bus when `pad_zones` / `pad_triggers` are provided.
    - Computes AURAL `measurement` metrics (`measure_aural_buffers`) and seals `output_sha256` with
      `human_listening: "not_performed"`.
    """
    b = _validate_backend(backend)
    out_p = Path(output_path)
    if out_p.exists():
        raise FileExistsError(f"Refusing to overwrite existing output_path: {out_p}")

    if isinstance(sample_rate, bool) or not isinstance(sample_rate, int) or sample_rate <= 0:
        raise ValueError(f"sample_rate must be a positive integer, got {sample_rate!r}")

    body_qn = _to_fraction(body_beats, field_name="body_beats")
    if body_qn <= 0:
        raise ValueError(f"body_beats must be > 0, got {body_beats!r}")

    tail_frac = _to_fraction(tail_sec, field_name="tail_sec")
    if tail_frac < 0:
        raise ValueError(f"tail_sec must be >= 0, got {tail_sec!r}")

    norm_tempo = _normalize_tempo_map(tempo_map)
    body_frames = qn_to_frame(body_qn, norm_tempo, sample_rate)
    tail_frames = int(round(tail_frac * Fraction(sample_rate, 1)))
    total_frames = body_frames + tail_frames
    if total_frames <= 0:
        raise ValueError(f"Computed total_frames must be > 0, got {total_frames}")

    lib, _ = load_wave6_lib(b)
    scheduled_events = _compile_scheduled_events(
        notes_or_events, norm_tempo, sample_rate, total_frames, lib
    )

    with PolySynthEngine(
        sample_rate=float(sample_rate), max_block_size=512, backend=b
    ) as synth:
        if preset_path is not None:
            load_preset(synth, preset_path)
            # Snap internal parameter smoothers cleanly to the loaded preset's initial targets.
            synth.reset()
        synth_l, synth_r = synth_render_events(synth, scheduled_events, total_frames)

    zone_count = 0
    trigger_count = 0
    if pad_zones or pad_triggers:
        pad_l, pad_r, zone_count, trigger_count = _render_pad_zone_bus(
            pad_zones=pad_zones or (),
            pad_triggers=pad_triggers or (),
            tempo_map=norm_tempo,
            sample_rate=sample_rate,
            total_frames=total_frames,
            backend=b,
        )
        mix_l = array.array("f", (a + p for a, p in zip(synth_l, pad_l)))
        mix_r = array.array("f", (a + p for a, p in zip(synth_r, pad_r)))
    else:
        mix_l = synth_l
        mix_r = synth_r

    measurement = measure_aural_buffers(
        mix_l,
        mix_r,
        float(sample_rate),
        start_frame=0,
        end_frame=total_frames,
        backend=b,
    )

    _write_wav_stereo_pcm16_exclusive(out_p, mix_l, mix_r, int(sample_rate))
    output_sha256 = _sha256_file(out_p)

    return {
        "schema": SCHEMA_MIDI_REFERENCE_RENDER,
        "profile": PROFILE_REFERENCE,
        "backend": b,
        "output_path": str(out_p),
        "output_sha256": output_sha256,
        "sample_rate": int(sample_rate),
        "channels": 2,
        "body_beats": float(body_qn),
        "tail_sec": float(tail_frac),
        "body_frames": int(body_frames),
        "tail_frames": int(tail_frames),
        "total_frames": int(total_frames),
        "scheduled_event_count": len(scheduled_events),
        "pad_zone_count": int(zone_count),
        "pad_trigger_count": int(trigger_count),
        "preset_path": str(preset_path) if preset_path is not None else None,
        "zero_implicit_mutation": True,
        "measurement": measurement,
        "human_listening": "not_performed",
    }


def midi_reference_compare_wavs(
    output_dir: str | Path,
    candidates: Mapping[str, Sequence[Any]],
    *,
    tempo_map: list[tuple[Fraction | float, float]] | Sequence[tuple[Fraction | int | float, float]] = (
        (0, 120.0),
    ),
    body_beats: Fraction | float,
    tail_sec: float = 1.0,
    sample_rate: int = 48_000,
    preset_path: str | Path | None = None,
    pad_zones: Sequence[Mapping[str, Any]] | Mapping[int, Mapping[str, Any]] | None = None,
    pad_triggers: Sequence[Any] | None = None,
    backend: BackendName = "rust",
) -> dict[str, Any]:
    """Render baseline (`no_addition`) and voicing alternatives with identical `sample_rate` & `total_frames`.

    Guarantees frame-locked A/B playhead alignment across all candidates for `pocket practice-review`,
    and performs an atomic pre-flight non-overwrite check before writing any candidate WAV.
    """
    b = _validate_backend(backend)
    if not isinstance(candidates, Mapping) or len(candidates) == 0:
        raise ValueError("candidates must be a non-empty mapping of candidate_id -> notes_or_events")

    out_dir = Path(output_dir)
    target_paths: dict[str, Path] = {}
    for raw_cid in candidates.keys():
        cid = str(raw_cid).strip()
        if not cid or "/" in cid or "\\" in cid or cid in (".", ".."):
            raise ValueError(f"Invalid candidate identifier {raw_cid!r}")
        wav_path = out_dir / f"{cid}.wav"
        if wav_path.exists():
            raise FileExistsError(
                f"Refusing to overwrite existing candidate output_path: {wav_path}"
            )
        target_paths[raw_cid] = wav_path

    receipts: dict[str, dict[str, Any]] = {}
    expected_sr: int | None = None
    expected_body: int | None = None
    expected_tail: int | None = None
    expected_total: int | None = None

    for raw_cid, events in candidates.items():
        rec = midi_reference_render_wav(
            target_paths[raw_cid],
            events,
            tempo_map=tempo_map,
            body_beats=body_beats,
            tail_sec=tail_sec,
            sample_rate=sample_rate,
            preset_path=preset_path,
            pad_zones=pad_zones,
            pad_triggers=pad_triggers,
            backend=b,
        )
        if expected_total is None:
            expected_sr = rec["sample_rate"]
            expected_body = rec["body_frames"]
            expected_tail = rec["tail_frames"]
            expected_total = rec["total_frames"]
        else:
            if (
                rec["sample_rate"] != expected_sr
                or rec["body_frames"] != expected_body
                or rec["tail_frames"] != expected_tail
                or rec["total_frames"] != expected_total
            ):
                raise RuntimeError(
                    f"Frame-lock invariant violated for candidate {raw_cid!r}: "
                    f"got ({rec['sample_rate']}, {rec['total_frames']}), "
                    f"expected ({expected_sr}, {expected_total})"
                )
        receipts[str(raw_cid)] = rec

    return {
        "schema": SCHEMA_MIDI_REFERENCE_COMPARE,
        "profile": PROFILE_REFERENCE,
        "backend": b,
        "output_dir": str(out_dir),
        "sample_rate": int(expected_sr or sample_rate),
        "body_frames": int(expected_body or 0),
        "tail_frames": int(expected_tail or 0),
        "total_frames": int(expected_total or 0),
        "frame_locked": True,
        "candidate_ids": list(receipts.keys()),
        "candidates": receipts,
        "human_listening": "not_performed",
    }
