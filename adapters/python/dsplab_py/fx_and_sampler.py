from __future__ import annotations

import array
import ctypes
from enum import IntEnum
from pathlib import Path
from typing import Literal, Sequence

from .engine import _find_library


class FxParamId(IntEnum):
    CHORUS_MIX = 0
    PHASER_MIX = 1
    COMP_THRESH_DB = 2
    COMP_RATIO = 3
    LIMITER_CEILING_DB = 4
    REVERB_MIX = 5
    REVERB_DECAY = 6
    REVERB_DAMPING = 7


def _to_float32_array(samples: Sequence[float] | array.array) -> array.array:
    if isinstance(samples, array.array) and samples.typecode == "f":
        return samples
    return array.array("f", (float(x) for x in samples))


def _float_ptr_at(buf: array.array, frame_offset: int = 0) -> ctypes.POINTER(ctypes.c_float):
    base_addr = buf.buffer_info()[0] + frame_offset * ctypes.sizeof(ctypes.c_float)
    return ctypes.cast(base_addr, ctypes.POINTER(ctypes.c_float))


class StereoFxEngine:
    """2-in/2-out stereo FX processor wrapping Rust (cdylib) or C++20 (shared) DspEffectProcessor.

    Signal chain: StereoChorus -> StereoPhaser -> LookaheadCompressorLimiter -> FdnReverb8.
    """

    CHORUS_MIX = int(FxParamId.CHORUS_MIX)
    PHASER_MIX = int(FxParamId.PHASER_MIX)
    COMP_THRESH_DB = int(FxParamId.COMP_THRESH_DB)
    COMP_RATIO = int(FxParamId.COMP_RATIO)
    LIMITER_CEILING_DB = int(FxParamId.LIMITER_CEILING_DB)
    REVERB_MIX = int(FxParamId.REVERB_MIX)
    REVERB_DECAY = int(FxParamId.REVERB_DECAY)
    REVERB_DAMPING = int(FxParamId.REVERB_DAMPING)

    def __init__(
        self,
        sample_rate: float = 48_000.0,
        max_block_size: int = 512,
        backend: Literal["rust", "cpp"] = "rust",
        lib_path: str | Path | None = None,
    ) -> None:
        if sample_rate <= 0:
            raise ValueError("sample_rate must be positive")
        if max_block_size <= 0:
            raise ValueError("max_block_size must be positive")
        repo_root = Path(__file__).resolve().parents[3]
        resolved = Path(lib_path) if lib_path else _find_library(backend, repo_root)
        self.sample_rate = float(sample_rate)
        self.max_block_size = int(max_block_size)
        self.backend = backend
        self.lib_path = resolved
        self._lib = ctypes.CDLL(str(resolved))
        self._bind_signatures()
        self._handle = self._lib.dsplab_fx_create(
            ctypes.c_double(self.sample_rate), ctypes.c_size_t(self.max_block_size)
        )
        if not self._handle:
            raise RuntimeError("dsplab_fx_create returned NULL")

    def _bind_signatures(self) -> None:
        self._lib.dsplab_fx_create.argtypes = [ctypes.c_double, ctypes.c_size_t]
        self._lib.dsplab_fx_create.restype = ctypes.c_void_p

        self._lib.dsplab_fx_destroy.argtypes = [ctypes.c_void_p]
        self._lib.dsplab_fx_destroy.restype = None

        self._lib.dsplab_fx_reset.argtypes = [ctypes.c_void_p]
        self._lib.dsplab_fx_reset.restype = None

        self._lib.dsplab_fx_set_param.argtypes = [
            ctypes.c_void_p,
            ctypes.c_uint32,
            ctypes.c_float,
        ]
        self._lib.dsplab_fx_set_param.restype = None

        self._lib.dsplab_fx_latency_samples.argtypes = [ctypes.c_void_p]
        self._lib.dsplab_fx_latency_samples.restype = ctypes.c_size_t

        self._lib.dsplab_fx_tail_samples.argtypes = [ctypes.c_void_p]
        self._lib.dsplab_fx_tail_samples.restype = ctypes.c_size_t

        self._lib.dsplab_fx_process.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float),
            ctypes.c_size_t,
        ]
        self._lib.dsplab_fx_process.restype = None

        self._set_bypass_mask_fn = getattr(self._lib, "dsplab_fx_set_bypass_mask", None)
        if self._set_bypass_mask_fn is not None:
            self._set_bypass_mask_fn.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
            self._set_bypass_mask_fn.restype = None

        self._get_bypass_mask_fn = getattr(self._lib, "dsplab_fx_get_bypass_mask", None)
        if self._get_bypass_mask_fn is not None:
            self._get_bypass_mask_fn.argtypes = [ctypes.c_void_p]
            self._get_bypass_mask_fn.restype = ctypes.c_uint32

    def reset(self) -> None:
        self._lib.dsplab_fx_reset(self._handle)

    def set_param(self, param_id: int | FxParamId, value: float) -> None:
        self._lib.dsplab_fx_set_param(self._handle, int(param_id), float(value))

    def set_bypass_mask(self, bypass_mask: int) -> None:
        if self._set_bypass_mask_fn is None:
            raise RuntimeError(
                f"Shared library {self.lib_path} does not export dsplab_fx_set_bypass_mask"
            )
        self._set_bypass_mask_fn(self._handle, int(bypass_mask) & 0xFFFFFFFF)

    def get_bypass_mask(self) -> int:
        if self._get_bypass_mask_fn is None:
            raise RuntimeError(
                f"Shared library {self.lib_path} does not export dsplab_fx_get_bypass_mask"
            )
        return int(self._get_bypass_mask_fn(self._handle))

    @property
    def bypass_mask(self) -> int:
        return self.get_bypass_mask()

    @bypass_mask.setter
    def bypass_mask(self, mask: int) -> None:
        self.set_bypass_mask(mask)

    @property
    def latency_samples(self) -> int:
        return int(self._lib.dsplab_fx_latency_samples(self._handle))

    @property
    def tail_samples(self) -> int:
        return int(self._lib.dsplab_fx_tail_samples(self._handle))

    def process(
        self,
        in_l: Sequence[float] | array.array,
        in_r: Sequence[float] | array.array,
    ) -> tuple[array.array, array.array]:
        src_l = _to_float32_array(in_l)
        src_r = _to_float32_array(in_r)
        total_frames = len(src_l)
        if total_frames != len(src_r):
            raise ValueError(f"Stereo input length mismatch: {total_frames} != {len(src_r)}")
        if total_frames == 0:
            return array.array("f"), array.array("f")

        out_l = array.array("f", [0.0]) * total_frames
        out_r = array.array("f", [0.0]) * total_frames
        offset = 0
        while offset < total_frames:
            chunk = min(self.max_block_size, total_frames - offset)
            self._lib.dsplab_fx_process(
                self._handle,
                _float_ptr_at(src_l, offset),
                _float_ptr_at(src_r, offset),
                _float_ptr_at(out_l, offset),
                _float_ptr_at(out_r, offset),
                chunk,
            )
            offset += chunk
        return out_l, out_r

    def close(self) -> None:
        if getattr(self, "_handle", None):
            self._lib.dsplab_fx_destroy(self._handle)
            self._handle = None

    def __enter__(self) -> "StereoFxEngine":
        return self

    def __exit__(self, *args) -> None:
        self.close()

    def __del__(self) -> None:
        self.close()


class SampleZonePlayer:
    """Frame-accurate sample-zone playback engine wrapping Rust or C++20 SampleZoneEngine."""

    def __init__(
        self,
        sample_rate: float = 48_000.0,
        max_block_size: int = 512,
        backend: Literal["rust", "cpp"] = "rust",
        lib_path: str | Path | None = None,
    ) -> None:
        if sample_rate <= 0:
            raise ValueError("sample_rate must be positive")
        if max_block_size <= 0:
            raise ValueError("max_block_size must be positive")
        repo_root = Path(__file__).resolve().parents[3]
        resolved = Path(lib_path) if lib_path else _find_library(backend, repo_root)
        self.sample_rate = float(sample_rate)
        self.max_block_size = int(max_block_size)
        self.backend = backend
        self.lib_path = resolved
        self._retained_buffers: list[tuple[array.array, array.array]] = []
        self._lib = ctypes.CDLL(str(resolved))
        self._bind_signatures()
        self._handle = self._lib.dsplab_sampler_create(
            ctypes.c_double(self.sample_rate), ctypes.c_size_t(self.max_block_size)
        )
        if not self._handle:
            raise RuntimeError("dsplab_sampler_create returned NULL")

    def _bind_signatures(self) -> None:
        self._lib.dsplab_sampler_create.argtypes = [ctypes.c_double, ctypes.c_size_t]
        self._lib.dsplab_sampler_create.restype = ctypes.c_void_p

        self._lib.dsplab_sampler_destroy.argtypes = [ctypes.c_void_p]
        self._lib.dsplab_sampler_destroy.restype = None

        self._lib.dsplab_sampler_load_zone.argtypes = [
            ctypes.c_void_p,
            ctypes.c_int32,
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float),
            ctypes.c_size_t,
            ctypes.c_size_t,
            ctypes.c_size_t,
            ctypes.c_int32,
            ctypes.c_int32,
            ctypes.c_float,
            ctypes.c_size_t,
            ctypes.c_size_t,
        ]
        self._lib.dsplab_sampler_load_zone.restype = ctypes.c_int32

        self._lib.dsplab_sampler_note_on.argtypes = [
            ctypes.c_void_p,
            ctypes.c_int32,
            ctypes.c_float,
        ]
        self._lib.dsplab_sampler_note_on.restype = None

        self._lib.dsplab_sampler_note_off.argtypes = [ctypes.c_void_p, ctypes.c_int32]
        self._lib.dsplab_sampler_note_off.restype = None

        self._lib.dsplab_sampler_process.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float),
            ctypes.c_size_t,
        ]
        self._lib.dsplab_sampler_process.restype = None

    def load_zone(
        self,
        midi_key: int,
        pcm_l: Sequence[float] | array.array,
        pcm_r: Sequence[float] | array.array,
        start_frame: int,
        end_frame: int,
        one_shot: bool = True,
        choke_group: int = 0,
        velocity_sensitivity: float = 0.0,
        fade_in_frames: int = 0,
        fade_out_frames: int = 0,
    ) -> int:
        # Store owned copies so buffer memory stays pinned for the lifetime of the player
        buf_l = array.array("f", (float(x) for x in pcm_l))
        buf_r = array.array("f", (float(x) for x in pcm_r))
        total_frames = len(buf_l)
        if total_frames != len(buf_r):
            raise ValueError(f"Zone PCM channel length mismatch: {total_frames} != {len(buf_r)}")
        if start_frame < 0 or end_frame < start_frame or end_frame > total_frames:
            raise ValueError(
                f"Invalid half-open [start_frame, end_frame) = [{start_frame}, {end_frame}) "
                f"for total_frames={total_frames}"
            )
        if fade_in_frames < 0 or fade_out_frames < 0:
            raise ValueError("fade_in_frames and fade_out_frames must be non-negative")

        self._retained_buffers.append((buf_l, buf_r))
        ptr_l = _float_ptr_at(buf_l, 0) if total_frames > 0 else ctypes.POINTER(ctypes.c_float)()
        ptr_r = _float_ptr_at(buf_r, 0) if total_frames > 0 else ctypes.POINTER(ctypes.c_float)()
        rc = int(
            self._lib.dsplab_sampler_load_zone(
                self._handle,
                int(midi_key),
                ptr_l,
                ptr_r,
                int(total_frames),
                int(start_frame),
                int(end_frame),
                1 if one_shot else 0,
                int(choke_group),
                float(velocity_sensitivity),
                int(fade_in_frames),
                int(fade_out_frames),
            )
        )
        if rc < 0:
            raise RuntimeError(f"dsplab_sampler_load_zone failed with status {rc}")
        return rc

    def note_on(self, midi_key: int, velocity: float = 0.8) -> None:
        self._lib.dsplab_sampler_note_on(self._handle, int(midi_key), float(velocity))

    def note_off(self, midi_key: int) -> None:
        self._lib.dsplab_sampler_note_off(self._handle, int(midi_key))

    def process(self, num_frames: int) -> tuple[array.array, array.array]:
        if num_frames < 0:
            raise ValueError("num_frames must be non-negative")
        if num_frames == 0:
            return array.array("f"), array.array("f")

        out_l = array.array("f", [0.0]) * num_frames
        out_r = array.array("f", [0.0]) * num_frames
        offset = 0
        while offset < num_frames:
            chunk = min(self.max_block_size, num_frames - offset)
            self._lib.dsplab_sampler_process(
                self._handle,
                _float_ptr_at(out_l, offset),
                _float_ptr_at(out_r, offset),
                chunk,
            )
            offset += chunk
        return out_l, out_r

    def close(self) -> None:
        if getattr(self, "_handle", None):
            self._lib.dsplab_sampler_destroy(self._handle)
            self._handle = None
        self._retained_buffers.clear()

    def __enter__(self) -> "SampleZonePlayer":
        return self

    def __exit__(self, *args) -> None:
        self.close()

    def __del__(self) -> None:
        self.close()
