from __future__ import annotations

import array
import ctypes
from enum import IntEnum
import json
from pathlib import Path
import sys
from typing import Any, Literal


class ParamId(IntEnum):
    WAVEFORM = 0
    CUTOFF_HZ = 1
    RESONANCE_Q = 2
    ATTACK_SEC = 3
    DECAY_SEC = 4
    SUSTAIN_LEVEL = 5
    RELEASE_SEC = 6
    DELAY_TIME_SEC = 7
    DELAY_FEEDBACK = 8
    DELAY_MIX = 9
    MASTER_GAIN = 10
    FILTER_ENV_AMT = 11
    LFO_RATE_HZ = 12
    LFO_DEPTH = 13
    DRIVE = 14
    FILTER_TYPE = 15
    UNISON_VOICES = 16
    UNISON_DETUNE_CENTS = 17
    PITCH_BEND_RANGE_SEMIS = 18


_WAVEFORM_ALIASES: dict[str, float] = {
    "sine": 0.0,
    "saw": 1.0,
    "sawtooth": 1.0,
    "square": 2.0,
}

_FILTER_TYPE_ALIASES: dict[str, float] = {
    "svf": 0.0,
    "svf_lowpass": 0.0,
    "tpt_svf": 0.0,
    "ladder": 1.0,
    "ladder_24db": 1.0,
    "zdf_ladder": 1.0,
}

PRESET_PARAM_MAP: dict[str, ParamId] = {
    "waveform": ParamId.WAVEFORM,
    "cutoff_hz": ParamId.CUTOFF_HZ,
    "resonance_q": ParamId.RESONANCE_Q,
    "attack_sec": ParamId.ATTACK_SEC,
    "decay_sec": ParamId.DECAY_SEC,
    "sustain_level": ParamId.SUSTAIN_LEVEL,
    "release_sec": ParamId.RELEASE_SEC,
    "delay_time_sec": ParamId.DELAY_TIME_SEC,
    "delay_feedback": ParamId.DELAY_FEEDBACK,
    "delay_mix": ParamId.DELAY_MIX,
    "master_gain": ParamId.MASTER_GAIN,
    "filter_env_amount": ParamId.FILTER_ENV_AMT,
    "filter_env_amt": ParamId.FILTER_ENV_AMT,
    "lfo_rate_hz": ParamId.LFO_RATE_HZ,
    "lfo_depth": ParamId.LFO_DEPTH,
    "drive": ParamId.DRIVE,
    "filter_type": ParamId.FILTER_TYPE,
    "unison_voices": ParamId.UNISON_VOICES,
    "unison_detune_cents": ParamId.UNISON_DETUNE_CENTS,
    "pitch_bend_range_semis": ParamId.PITCH_BEND_RANGE_SEMIS,
}


def _coerce_param_value(param_id: ParamId, raw_value: Any) -> float:
    if isinstance(raw_value, str):
        key = raw_value.strip().lower()
        if param_id == ParamId.WAVEFORM and key in _WAVEFORM_ALIASES:
            return _WAVEFORM_ALIASES[key]
        if param_id == ParamId.FILTER_TYPE and key in _FILTER_TYPE_ALIASES:
            return _FILTER_TYPE_ALIASES[key]
    return float(raw_value)


def _lib_ext() -> str:
    if sys.platform == "darwin":
        return ".dylib"
    if sys.platform == "win32":
        return ".dll"
    return ".so"


def _find_library(backend: Literal["rust", "cpp"], repo_root: Path) -> Path:
    ext = _lib_ext()
    if backend == "rust":
        candidates = [
            repo_root / "rust" / "target" / "release" / f"libdsp_ffi{ext}",
            repo_root / "rust" / "target" / "debug" / f"libdsp_ffi{ext}",
        ]
    else:
        candidates = [
            repo_root / "build-plugin" / "cpp" / "core" / f"libdsp_core_shared{ext}",
            repo_root / "build" / "cpp" / "core" / f"libdsp_core_shared{ext}",
        ]
    for path in candidates:
        if path.exists():
            return path
    raise FileNotFoundError(
        f"Could not find {backend} shared library. Checked: {[str(c) for c in candidates]}"
    )


class PolySynthEngine:
    """Zero-copy Python FFI adapter targeting either the Rust (cdylib) or C++20 (shared) DSP core."""

    def __init__(
        self,
        sample_rate: float = 48_000.0,
        max_block_size: int = 512,
        backend: Literal["rust", "cpp"] = "rust",
        lib_path: str | Path | None = None,
    ) -> None:
        repo_root = Path(__file__).resolve().parents[3]
        resolved = Path(lib_path) if lib_path else _find_library(backend, repo_root)
        self.sample_rate = float(sample_rate)
        self.max_block_size = int(max_block_size)
        self.backend = backend
        self.lib_path = resolved
        self._lib = ctypes.CDLL(str(resolved))
        self._bind_signatures()
        self._handle = self._lib.dsplab_synth_create(
            ctypes.c_double(sample_rate), ctypes.c_size_t(max_block_size)
        )
        if not self._handle:
            raise RuntimeError("dsplab_synth_create returned NULL")
        self._param_cache: dict[ParamId, float] = {
            ParamId.CUTOFF_HZ: 2000.0,
            ParamId.RESONANCE_Q: 0.707,
            ParamId.DRIVE: 1.0,
            ParamId.FILTER_TYPE: 0.0,
            ParamId.UNISON_VOICES: 1.0,
            ParamId.UNISON_DETUNE_CENTS: 12.0,
            ParamId.MASTER_GAIN: 0.5,
            ParamId.PITCH_BEND_RANGE_SEMIS: 48.0,
        }

    def _bind_signatures(self) -> None:
        self._lib.dsplab_synth_create.argtypes = [ctypes.c_double, ctypes.c_size_t]
        self._lib.dsplab_synth_create.restype = ctypes.c_void_p

        self._lib.dsplab_synth_destroy.argtypes = [ctypes.c_void_p]
        self._lib.dsplab_synth_destroy.restype = None

        self._lib.dsplab_synth_reset.argtypes = [ctypes.c_void_p]
        self._lib.dsplab_synth_reset.restype = None

        self._lib.dsplab_synth_note_on.argtypes = [ctypes.c_void_p, ctypes.c_int32, ctypes.c_float]
        self._lib.dsplab_synth_note_on.restype = None

        self._lib.dsplab_synth_note_off.argtypes = [ctypes.c_void_p, ctypes.c_int32]
        self._lib.dsplab_synth_note_off.restype = None

        self._lib.dsplab_synth_set_param.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_float]
        self._lib.dsplab_synth_set_param.restype = None

        self._lib.dsplab_synth_process.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float),
            ctypes.c_size_t,
        ]
        self._lib.dsplab_synth_process.restype = None

        self._set_note_expression_fn = getattr(
            self._lib, "dsplab_synth_set_note_expression", None
        )
        if self._set_note_expression_fn is not None:
            self._set_note_expression_fn.argtypes = [
                ctypes.c_void_p,
                ctypes.c_int32,
                ctypes.c_float,
                ctypes.c_float,
                ctypes.c_float,
            ]
            self._set_note_expression_fn.restype = None

        self._set_sustain_fn = getattr(self._lib, "dsplab_synth_set_sustain", None)
        if self._set_sustain_fn is not None:
            self._set_sustain_fn.argtypes = [ctypes.c_void_p, ctypes.c_int32]
            self._set_sustain_fn.restype = None

        self._panic_fn = getattr(self._lib, "dsplab_synth_panic", None)
        if self._panic_fn is not None:
            self._panic_fn.argtypes = [ctypes.c_void_p]
            self._panic_fn.restype = None

        self._seek_flush_fn = getattr(self._lib, "dsplab_synth_seek_flush", None)
        if self._seek_flush_fn is not None:
            self._seek_flush_fn.argtypes = [ctypes.c_void_p]
            self._seek_flush_fn.restype = None

        self._get_param_fn = getattr(self._lib, "dsplab_synth_get_param", None)
        if self._get_param_fn is not None:
            self._get_param_fn.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
            self._get_param_fn.restype = ctypes.c_float

        self._note_on_ch_fn = getattr(self._lib, "dsplab_synth_note_on_ch", None)
        if self._note_on_ch_fn is not None:
            self._note_on_ch_fn.argtypes = [
                ctypes.c_void_p,
                ctypes.c_uint8,
                ctypes.c_int32,
                ctypes.c_float,
            ]
            self._note_on_ch_fn.restype = None

        self._note_off_ch_fn = getattr(self._lib, "dsplab_synth_note_off_ch", None)
        if self._note_off_ch_fn is not None:
            self._note_off_ch_fn.argtypes = [ctypes.c_void_p, ctypes.c_uint8, ctypes.c_int32]
            self._note_off_ch_fn.restype = None

        self._set_ch_expression_fn = getattr(self._lib, "dsplab_synth_set_ch_expression", None)
        if self._set_ch_expression_fn is not None:
            self._set_ch_expression_fn.argtypes = [
                ctypes.c_void_p,
                ctypes.c_uint8,
                ctypes.c_float,
                ctypes.c_float,
                ctypes.c_float,
            ]
            self._set_ch_expression_fn.restype = None

    def reset(self) -> None:
        self._lib.dsplab_synth_reset(self._handle)

    def note_on(self, midi_note: int, velocity: float = 0.8) -> None:
        self._lib.dsplab_synth_note_on(self._handle, int(midi_note), float(velocity))

    def note_off(self, midi_note: int) -> None:
        self._lib.dsplab_synth_note_off(self._handle, int(midi_note))

    def set_sustain(self, down: bool) -> None:
        if self._set_sustain_fn is not None:
            self._set_sustain_fn(self._handle, 1 if down else 0)

    def panic(self) -> None:
        if self._panic_fn is not None:
            self._panic_fn(self._handle)
        else:
            self.reset()

    def seek_flush(self) -> None:
        if self._seek_flush_fn is not None:
            self._seek_flush_fn(self._handle)
        else:
            self.reset()

    def set_note_expression(
        self,
        midi_note: int,
        pitch_bend_semis: float = 0.0,
        timbre: float = 0.0,
        pressure: float = 0.0,
    ) -> None:
        if self._set_note_expression_fn is not None:
            self._set_note_expression_fn(
                self._handle,
                int(midi_note),
                float(pitch_bend_semis),
                float(timbre),
                float(pressure),
            )

    def set_param(self, param: ParamId | int, value: float) -> None:
        param_id = ParamId(param)
        fval = float(value)
        self._param_cache[param_id] = fval
        self._lib.dsplab_synth_set_param(self._handle, int(param_id), fval)

    def get_param(self, param: ParamId | int) -> float:
        param_id = ParamId(param)
        if self._get_param_fn is None:
            raise RuntimeError(f"Shared library {self.lib_path} does not export dsplab_synth_get_param")
        return float(self._get_param_fn(self._handle, int(param_id)))

    def note_on_ch(self, channel: int, midi_note: int, velocity: float = 0.8) -> None:
        if self._note_on_ch_fn is None:
            raise RuntimeError(f"Shared library {self.lib_path} does not export dsplab_synth_note_on_ch")
        self._note_on_ch_fn(self._handle, int(channel) & 0xFF, int(midi_note), float(velocity))

    def note_off_ch(self, channel: int, midi_note: int) -> None:
        if self._note_off_ch_fn is None:
            raise RuntimeError(f"Shared library {self.lib_path} does not export dsplab_synth_note_off_ch")
        self._note_off_ch_fn(self._handle, int(channel) & 0xFF, int(midi_note))

    def set_ch_expression(
        self,
        channel: int,
        pitch_bend_norm: float = 0.0,
        timbre: float = 0.0,
        pressure: float = 0.0,
    ) -> None:
        if self._set_ch_expression_fn is None:
            raise RuntimeError(
                f"Shared library {self.lib_path} does not export dsplab_synth_set_ch_expression"
            )
        self._set_ch_expression_fn(
            self._handle,
            int(channel) & 0xFF,
            float(pitch_bend_norm),
            float(timbre),
            float(pressure),
        )

    @property
    def cutoff_hz(self) -> float:
        return self._param_cache[ParamId.CUTOFF_HZ]

    @cutoff_hz.setter
    def cutoff_hz(self, value: float) -> None:
        self.set_param(ParamId.CUTOFF_HZ, float(value))

    @property
    def resonance_q(self) -> float:
        return self._param_cache[ParamId.RESONANCE_Q]

    @resonance_q.setter
    def resonance_q(self, value: float) -> None:
        self.set_param(ParamId.RESONANCE_Q, float(value))

    @property
    def drive(self) -> float:
        return self._param_cache[ParamId.DRIVE]

    @drive.setter
    def drive(self, value: float) -> None:
        self.set_param(ParamId.DRIVE, float(value))

    @property
    def filter_type(self) -> int:
        return int(round(self._param_cache[ParamId.FILTER_TYPE]))

    @filter_type.setter
    def filter_type(self, value: int | float | str) -> None:
        coerced = _coerce_param_value(ParamId.FILTER_TYPE, value)
        self.set_param(ParamId.FILTER_TYPE, coerced)

    @property
    def unison_voices(self) -> int:
        return int(round(self._param_cache[ParamId.UNISON_VOICES]))

    @unison_voices.setter
    def unison_voices(self, value: int | float) -> None:
        self.set_param(ParamId.UNISON_VOICES, float(int(round(value))))

    @property
    def unison_detune_cents(self) -> float:
        return self._param_cache[ParamId.UNISON_DETUNE_CENTS]

    @unison_detune_cents.setter
    def unison_detune_cents(self, value: float) -> None:
        self.set_param(ParamId.UNISON_DETUNE_CENTS, float(value))

    @property
    def master_gain(self) -> float:
        return self._param_cache[ParamId.MASTER_GAIN]

    @master_gain.setter
    def master_gain(self, value: float) -> None:
        self.set_param(ParamId.MASTER_GAIN, float(value))

    def load_preset(self, json_path: str | Path) -> dict[str, Any]:
        """Load and apply a dsplab.preset/v1 JSON preset to this engine."""
        return load_preset(self, json_path)

    def process_into_numpy(self, out_l, out_r) -> None:
        """Zero-copy render directly into C-contiguous float32 NumPy arrays."""
        if out_l.dtype != "float32" or out_r.dtype != "float32":
            raise TypeError("out_l and out_r must be float32 NumPy arrays")
        if not (out_l.flags["C_CONTIGUOUS"] and out_r.flags["C_CONTIGUOUS"]):
            raise ValueError("out_l and out_r must be C-contiguous")
        n = min(out_l.size, out_r.size)
        ptr_l = out_l.ctypes.data_as(ctypes.POINTER(ctypes.c_float))
        ptr_r = out_r.ctypes.data_as(ctypes.POINTER(ctypes.c_float))
        self._lib.dsplab_synth_process(self._handle, ptr_l, ptr_r, n)

    def process(self, num_frames: int) -> tuple[array.array, array.array]:
        """Zero-copy render into stdlib float32 arrays (works without NumPy)."""
        out_l = array.array("f", [0.0]) * num_frames
        out_r = array.array("f", [0.0]) * num_frames
        ptr_l = ctypes.cast(out_l.buffer_info()[0], ctypes.POINTER(ctypes.c_float))
        ptr_r = ctypes.cast(out_r.buffer_info()[0], ctypes.POINTER(ctypes.c_float))
        self._lib.dsplab_synth_process(self._handle, ptr_l, ptr_r, num_frames)
        return out_l, out_r

    def close(self) -> None:
        if getattr(self, "_handle", None):
            self._lib.dsplab_synth_destroy(self._handle)
            self._handle = None

    def __enter__(self) -> "PolySynthEngine":
        return self

    def __exit__(self, *args) -> None:
        self.close()

    def __del__(self) -> None:
        self.close()


def load_preset(engine: PolySynthEngine, json_path: str | Path) -> dict[str, Any]:
    """Read a dsplab.preset/v1 JSON file and apply all supported params to engine."""
    path = Path(json_path)
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError(f"Preset {path} must be a JSON object")
    schema = data.get("schema")
    if schema != "dsplab.preset/v1":
        raise ValueError(
            f"Unsupported preset schema in {path}: expected 'dsplab.preset/v1', got {schema!r}"
        )
    params = data.get("params")
    if not isinstance(params, dict):
        raise ValueError(f"Preset {path} missing 'params' object")

    for key, raw_value in params.items():
        param_id = PRESET_PARAM_MAP.get(key)
        if param_id is not None:
            engine.set_param(param_id, _coerce_param_value(param_id, raw_value))
    return data
