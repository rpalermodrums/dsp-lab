from __future__ import annotations

import array
import ctypes
from enum import IntEnum
from pathlib import Path
import sys
from typing import Literal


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
        self.backend = backend
        self.lib_path = resolved
        self._lib = ctypes.CDLL(str(resolved))
        self._bind_signatures()
        self._handle = self._lib.dsplab_synth_create(
            ctypes.c_double(sample_rate), ctypes.c_size_t(max_block_size)
        )
        if not self._handle:
            raise RuntimeError("dsplab_synth_create returned NULL")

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

    def reset(self) -> None:
        self._lib.dsplab_synth_reset(self._handle)

    def note_on(self, midi_note: int, velocity: float = 0.8) -> None:
        self._lib.dsplab_synth_note_on(self._handle, int(midi_note), float(velocity))

    def note_off(self, midi_note: int) -> None:
        self._lib.dsplab_synth_note_off(self._handle, int(midi_note))

    def set_param(self, param: ParamId, value: float) -> None:
        self._lib.dsplab_synth_set_param(self._handle, int(param), float(value))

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
