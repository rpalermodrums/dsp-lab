from __future__ import annotations

import array
import ctypes
import math
from pathlib import Path
from typing import Any, Mapping, Sequence

from .engine import _find_library
from .pocket_adapters import (
    BackendName,
    _WAVE7_SYMBOLS,
    _f32_ptr,
    _repo_root,
    _validate_backend,
)

WAVE7_SYMBOLS: tuple[str, ...] = _WAVE7_SYMBOLS
MAX_PATTERN_NOTES = 32


class DspLabPatternNote(ctypes.Structure):
    """ctypes layout matching `dsplab_pattern_note_t` across C++20 and Rust FFI."""

    _fields_ = [
        ("start_milli_qn", ctypes.c_int64),
        ("duration_milli_qn", ctypes.c_int64),
        ("midi_note", ctypes.c_int32),
        ("velocity", ctypes.c_float),
    ]

    def to_dict(self) -> dict[str, Any]:
        return {
            "start_milli_qn": int(self.start_milli_qn),
            "duration_milli_qn": int(self.duration_milli_qn),
            "midi_note": int(self.midi_note),
            "velocity": float(self.velocity),
        }


class DspLabTransportState(ctypes.Structure):
    """ctypes layout matching `dsplab_transport_state_t` across C++20 and Rust FFI."""

    _fields_ = [
        ("hardware_frames", ctypes.c_uint64),
        ("arrangement_milli_qn", ctypes.c_int64),
        ("current_bar", ctypes.c_int32),
        ("active_pattern_id", ctypes.c_uint32),
        ("pending_pattern_id", ctypes.c_uint32),
        ("overload_recoveries", ctypes.c_uint32),
        ("human_takeover_active", ctypes.c_int32),
    ]

    def to_dict(self) -> dict[str, Any]:
        return {
            "hardware_frames": int(self.hardware_frames),
            "arrangement_milli_qn": int(self.arrangement_milli_qn),
            "current_bar": int(self.current_bar),
            "active_pattern_id": int(self.active_pattern_id),
            "pending_pattern_id": int(self.pending_pattern_id),
            "overload_recoveries": int(self.overload_recoveries),
            "human_takeover_active": int(self.human_takeover_active),
        }


def make_pattern_note(
    start_milli_qn: int,
    duration_milli_qn: int,
    midi_note: int,
    velocity: float = 0.8,
) -> DspLabPatternNote:
    """Construct a validated `DspLabPatternNote` (`1000 milli_qn == 1 quarter note`)."""
    if isinstance(start_milli_qn, bool) or not isinstance(start_milli_qn, int) or start_milli_qn < 0:
        raise ValueError(f"start_milli_qn must be a non-negative integer, got {start_milli_qn!r}")
    if isinstance(duration_milli_qn, bool) or not isinstance(duration_milli_qn, int) or duration_milli_qn <= 0:
        raise ValueError(f"duration_milli_qn must be a positive integer, got {duration_milli_qn!r}")
    if isinstance(midi_note, bool) or not isinstance(midi_note, int) or not (0 <= midi_note <= 127):
        raise ValueError(f"midi_note must be an integer in [0, 127], got {midi_note!r}")
    v = float(velocity)
    if not math.isfinite(v):
        raise ValueError(f"velocity must be finite, got {velocity!r}")
    v = max(0.0, min(1.0, v / 127.0 if v > 1.0 else v))
    return DspLabPatternNote(
        start_milli_qn=int(start_milli_qn),
        duration_milli_qn=int(duration_milli_qn),
        midi_note=int(midi_note),
        velocity=float(v),
    )


def _coerce_pattern_note(
    item: DspLabPatternNote | Mapping[str, Any] | Sequence[Any],
) -> DspLabPatternNote:
    if isinstance(item, DspLabPatternNote):
        return DspLabPatternNote(
            start_milli_qn=int(item.start_milli_qn),
            duration_milli_qn=int(item.duration_milli_qn),
            midi_note=int(item.midi_note),
            velocity=float(item.velocity),
        )
    if isinstance(item, Mapping):
        if "start_milli_qn" in item:
            s_mqn = int(item["start_milli_qn"])
        elif "start_qn" in item:
            s_mqn = int(round(float(item["start_qn"]) * 1000.0))
        else:
            s_mqn = 0

        if "duration_milli_qn" in item:
            d_mqn = int(item["duration_milli_qn"])
        elif "duration_qn" in item:
            d_mqn = int(round(float(item["duration_qn"]) * 1000.0))
        else:
            raise ValueError(f"Pattern note mapping missing 'duration_milli_qn'/'duration_qn': {item!r}")

        raw_note = item.get("midi_note", item.get("note", item.get("pitch")))
        if raw_note is None:
            raise ValueError(f"Pattern note mapping missing 'midi_note'/'note': {item!r}")
        vel = float(item.get("velocity", 0.8))
        return make_pattern_note(s_mqn, d_mqn, int(raw_note), vel)

    if isinstance(item, (tuple, list)):
        if len(item) < 3 or len(item) > 4:
            raise ValueError(
                f"Pattern note tuple must be (start_milli_qn, duration_milli_qn, midi_note[, velocity]), got {item!r}"
            )
        vel = float(item[3]) if len(item) == 4 else 0.8
        return make_pattern_note(int(item[0]), int(item[1]), int(item[2]), vel)

    raise TypeError(f"Unsupported pattern note representation: {item!r}")


def _bind_wave7_signatures(lib: ctypes.CDLL) -> None:
    """Bind all 12 `dsplab_transport_*` Wave 7 C-ABI function prototypes on `lib`."""
    lib.dsplab_transport_create.argtypes = [ctypes.c_double, ctypes.c_size_t]
    lib.dsplab_transport_create.restype = ctypes.c_void_p

    lib.dsplab_transport_destroy.argtypes = [ctypes.c_void_p]
    lib.dsplab_transport_destroy.restype = None

    lib.dsplab_transport_reset.argtypes = [ctypes.c_void_p]
    lib.dsplab_transport_reset.restype = None

    lib.dsplab_transport_set_tempo.argtypes = [
        ctypes.c_void_p,
        ctypes.c_double,
        ctypes.c_int32,
    ]
    lib.dsplab_transport_set_tempo.restype = None

    lib.dsplab_transport_stage_pattern.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint32,
        ctypes.c_int64,
        ctypes.POINTER(DspLabPatternNote),
        ctypes.c_size_t,
        ctypes.c_int32,
    ]
    lib.dsplab_transport_stage_pattern.restype = ctypes.c_int32

    lib.dsplab_transport_human_note_on.argtypes = [
        ctypes.c_void_p,
        ctypes.c_int32,
        ctypes.c_float,
    ]
    lib.dsplab_transport_human_note_on.restype = None

    lib.dsplab_transport_human_note_off.argtypes = [
        ctypes.c_void_p,
        ctypes.c_int32,
    ]
    lib.dsplab_transport_human_note_off.restype = None

    lib.dsplab_transport_set_human_takeover.argtypes = [
        ctypes.c_void_p,
        ctypes.c_int32,
    ]
    lib.dsplab_transport_set_human_takeover.restype = None

    lib.dsplab_transport_notify_overload.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint32,
    ]
    lib.dsplab_transport_notify_overload.restype = None

    lib.dsplab_transport_panic.argtypes = [ctypes.c_void_p]
    lib.dsplab_transport_panic.restype = None

    lib.dsplab_transport_get_state.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(DspLabTransportState),
    ]
    lib.dsplab_transport_get_state.restype = None

    lib.dsplab_transport_process.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_size_t,
    ]
    lib.dsplab_transport_process.restype = None


def load_wave7_lib(
    backend: BackendName = "rust",
    lib_path: str | Path | None = None,
) -> tuple[ctypes.CDLL, Path]:
    """Load and bind all 12 Wave 7 `dsplab_transport_*` C-ABI symbols for `backend`."""
    b = _validate_backend(backend)
    resolved = Path(lib_path) if lib_path is not None else _find_library(b, _repo_root())
    lib = ctypes.CDLL(str(resolved))

    missing = [sym for sym in WAVE7_SYMBOLS if not hasattr(lib, sym)]
    if missing:
        raise RuntimeError(
            f"Shared library {resolved} ({b}) is missing Wave 7 C-ABI symbols: {missing}"
        )

    _bind_wave7_signatures(lib)
    return lib, resolved


class MusicalTransportEngine:
    """Context-managed dual-clock real-time musical transport (`dsplab_transport_e9/v1`).

    Wraps C++20 or Rust `dsplab_transport_*` across identical C-ABI symbols:
    - Zero-drift integer rational clock (`hardware_frames` + exact `arrangement_milli_qn`).
    - Bar-quantized mid-block pattern handoff (`stage_pattern(..., quantize_to_bar=True)`).
    - Live human MIDI takeover (`set_human_takeover(True)`) silencing channel-1 accompaniment
      while keeping channel-0 human notes uninterrupted.
    - Fault-injected XRUN/overload phase-preserving recovery (`notify_overload`) & `panic()`.
    """

    def __init__(
        self,
        sample_rate: float = 48_000.0,
        max_block_size: int = 512,
        backend: BackendName = "rust",
        lib_path: str | Path | None = None,
    ) -> None:
        if not math.isfinite(sample_rate) or float(sample_rate) <= 0.0:
            raise ValueError(f"sample_rate must be positive and finite, got {sample_rate!r}")
        if isinstance(max_block_size, bool) or not isinstance(max_block_size, int) or max_block_size <= 0:
            raise ValueError(f"max_block_size must be a positive integer, got {max_block_size!r}")

        b = _validate_backend(backend)
        lib, resolved = load_wave7_lib(b, lib_path=lib_path)

        self.sample_rate = float(sample_rate)
        self.max_block_size = int(max_block_size)
        self.backend: BackendName = b
        self.lib_path = resolved
        self._lib = lib
        self._handle = self._lib.dsplab_transport_create(
            ctypes.c_double(self.sample_rate),
            ctypes.c_size_t(self.max_block_size),
        )
        if not self._handle:
            raise RuntimeError("dsplab_transport_create returned NULL")

    def _require_handle(self) -> ctypes.c_void_p:
        if not getattr(self, "_handle", None):
            raise RuntimeError("MusicalTransportEngine has already been closed")
        return self._handle

    def reset(self) -> None:
        self._lib.dsplab_transport_reset(self._require_handle())

    def set_tempo(self, bpm: float, beats_per_bar: int = 4) -> None:
        if not math.isfinite(bpm) or float(bpm) <= 0.0:
            raise ValueError(f"bpm must be positive and finite, got {bpm!r}")
        if isinstance(beats_per_bar, bool) or not isinstance(beats_per_bar, int) or beats_per_bar < 1:
            raise ValueError(f"beats_per_bar must be a positive integer, got {beats_per_bar!r}")
        self._lib.dsplab_transport_set_tempo(
            self._require_handle(),
            ctypes.c_double(float(bpm)),
            ctypes.c_int32(int(beats_per_bar)),
        )

    def stage_pattern(
        self,
        pattern_id: int,
        length_milli_qn: int,
        notes: Sequence[DspLabPatternNote | Mapping[str, Any] | Sequence[Any]],
        quantize_to_bar: bool = True,
    ) -> int:
        if isinstance(pattern_id, bool) or not isinstance(pattern_id, int) or pattern_id < 0:
            raise ValueError(f"pattern_id must be a non-negative integer, got {pattern_id!r}")
        if isinstance(length_milli_qn, bool) or not isinstance(length_milli_qn, int) or length_milli_qn <= 0:
            raise ValueError(f"length_milli_qn must be a positive integer, got {length_milli_qn!r}")

        coerced = [_coerce_pattern_note(n) for n in notes]
        num_notes = len(coerced)
        if num_notes > MAX_PATTERN_NOTES:
            raise ValueError(
                f"Pattern contains {num_notes} notes; maximum supported is {MAX_PATTERN_NOTES}"
            )

        if num_notes > 0:
            c_arr_type = DspLabPatternNote * num_notes
            c_notes = c_arr_type(*coerced)
        else:
            # Non-null aligned pointer even for 0 notes for strict Rust FFI slice safety.
            c_arr_type = DspLabPatternNote * 1
            c_notes = c_arr_type()

        notes_ptr = ctypes.cast(c_notes, ctypes.POINTER(DspLabPatternNote))
        rc = int(
            self._lib.dsplab_transport_stage_pattern(
                self._require_handle(),
                ctypes.c_uint32(int(pattern_id)),
                ctypes.c_int64(int(length_milli_qn)),
                notes_ptr,
                ctypes.c_size_t(num_notes),
                ctypes.c_int32(1 if bool(quantize_to_bar) else 0),
            )
        )
        if rc != 0:
            raise RuntimeError(f"dsplab_transport_stage_pattern failed with error code {rc}")
        return rc

    def human_note_on(self, midi_note: int, velocity: float = 0.8) -> None:
        v = float(velocity)
        if not math.isfinite(v):
            raise ValueError(f"velocity must be finite, got {velocity!r}")
        v = max(0.0, min(1.0, v / 127.0 if v > 1.0 else v))
        self._lib.dsplab_transport_human_note_on(
            self._require_handle(),
            ctypes.c_int32(int(midi_note)),
            ctypes.c_float(v),
        )

    def human_note_off(self, midi_note: int) -> None:
        self._lib.dsplab_transport_human_note_off(
            self._require_handle(),
            ctypes.c_int32(int(midi_note)),
        )

    def set_human_takeover(self, active: bool) -> None:
        self._lib.dsplab_transport_set_human_takeover(
            self._require_handle(),
            ctypes.c_int32(1 if bool(active) else 0),
        )

    def notify_overload(self, dropped_frames: int) -> None:
        if isinstance(dropped_frames, bool) or not isinstance(dropped_frames, int) or dropped_frames < 0:
            raise ValueError(f"dropped_frames must be a non-negative integer, got {dropped_frames!r}")
        self._lib.dsplab_transport_notify_overload(
            self._require_handle(),
            ctypes.c_uint32(int(dropped_frames)),
        )

    def panic(self) -> None:
        self._lib.dsplab_transport_panic(self._require_handle())

    def get_state(self) -> DspLabTransportState:
        st = DspLabTransportState()
        self._lib.dsplab_transport_get_state(self._require_handle(), ctypes.byref(st))
        return st

    def process(self, num_frames: int) -> tuple[array.array, array.array]:
        if isinstance(num_frames, bool) or not isinstance(num_frames, int) or num_frames < 0:
            raise ValueError(f"num_frames must be a non-negative integer, got {num_frames!r}")
        if num_frames == 0:
            return array.array("f"), array.array("f")

        out_l = array.array("f", [0.0]) * num_frames
        out_r = array.array("f", [0.0]) * num_frames
        self._lib.dsplab_transport_process(
            self._require_handle(),
            _f32_ptr(out_l),
            _f32_ptr(out_r),
            ctypes.c_size_t(num_frames),
        )
        return out_l, out_r

    def close(self) -> None:
        if getattr(self, "_handle", None):
            self._lib.dsplab_transport_destroy(self._handle)
            self._handle = None

    def __enter__(self) -> "MusicalTransportEngine":
        return self

    def __exit__(self, *args: Any) -> None:
        self.close()

    def __del__(self) -> None:
        self.close()
