from __future__ import annotations

import array
import ctypes
import hashlib
import math
from pathlib import Path
import struct
import sys
from typing import Any, Literal, Sequence
import wave

from .engine import _find_library

BackendName = Literal["rust", "cpp"]

SCHEMA_CAPABILITIES = "dsplab.capabilities/v1"
SCHEMA_RESAMPLE = "dsplab.dsp-resample/v1"
SCHEMA_PREROLL_WARP = "dsplab.dsp-preroll-warp/v1"
SCHEMA_AURAL_MEASUREMENT = "dsplab.aural-measurement/v1"
SCHEMA_STEM_EQ = "dsplab.stem-eq/v1"

PROFILE_SINC = "dsplab_sinc/v1"
PROFILE_PVOC_TRANSIENT = "dsplab_pvoc_transient/v1"
PROFILE_AURAL_MEASURE = "dsplab_aural_measure/v1"
PROFILE_STEM_EQ = "dsplab_stem_eq/v1"
PROFILE_REFERENCE = "dsplab_reference/v1"
PROFILE_TRANSPORT_E9 = "dsplab_transport_e9/v1"
PROFILE_CLASP_WORKBENCH = "dsplab_clasp_workbench/v1"

_WAVE5_SYMBOLS: tuple[str, ...] = (
    "dsplab_sinc_output_frames",
    "dsplab_sinc_resample_stereo",
    "dsplab_pvoc_output_frames",
    "dsplab_pvoc_time_stretch_stereo",
    "dsplab_aural_measure_stereo",
    "dsplab_stem_eq_mid_side",
)

_WAVE6_SYMBOLS: tuple[str, ...] = (
    "dsplab_param_norm_to_phys",
    "dsplab_param_phys_to_norm",
    "dsplab_synth_get_param",
    "dsplab_synth_note_on_ch",
    "dsplab_synth_note_off_ch",
    "dsplab_synth_set_ch_expression",
    "dsplab_synth_render_events",
    "dsplab_synth_export_snapshot",
    "dsplab_synth_import_snapshot",
    "dsplab_fx_set_bypass_mask",
    "dsplab_fx_get_bypass_mask",
)

_WAVE7_SYMBOLS: tuple[str, ...] = (
    "dsplab_transport_create",
    "dsplab_transport_destroy",
    "dsplab_transport_reset",
    "dsplab_transport_set_tempo",
    "dsplab_transport_stage_pattern",
    "dsplab_transport_human_note_on",
    "dsplab_transport_human_note_off",
    "dsplab_transport_set_human_takeover",
    "dsplab_transport_notify_overload",
    "dsplab_transport_panic",
    "dsplab_transport_get_state",
    "dsplab_transport_process",
)


class DspLabAuralMetrics(ctypes.Structure):
    """ctypes layout matching `dsplab_aural_metrics_t` across C++20 and Rust FFI."""

    _fields_ = [
        ("integrated_lufs", ctypes.c_double),
        ("max_momentary_lufs", ctypes.c_double),
        ("max_short_term_lufs", ctypes.c_double),
        ("true_peak_dbtp", ctypes.c_double),
        ("true_peak_frame", ctypes.c_size_t),
        ("spectral_centroid_hz", ctypes.c_double),
        ("mean_spectral_flux", ctypes.c_double),
        ("analyzed_start_frame", ctypes.c_size_t),
        ("analyzed_end_frame", ctypes.c_size_t),
    ]


def _repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def _to_f32_array(samples: Sequence[float] | array.array) -> array.array:
    if isinstance(samples, array.array) and samples.typecode == "f":
        return samples
    return array.array("f", (float(x) for x in samples))


def _f32_ptr(buf: array.array) -> ctypes.POINTER(ctypes.c_float):
    if len(buf) == 0:
        return ctypes.POINTER(ctypes.c_float)()
    return ctypes.cast(buf.buffer_info()[0], ctypes.POINTER(ctypes.c_float))


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def _validate_backend(backend: str) -> BackendName:
    if backend not in ("rust", "cpp"):
        raise ValueError(f"Unsupported backend {backend!r}; expected 'rust' or 'cpp'")
    return backend  # type: ignore[return-value]


def _load_wave5_lib(
    backend: BackendName = "rust",
    lib_path: str | Path | None = None,
) -> tuple[ctypes.CDLL, Path]:
    b = _validate_backend(backend)
    resolved = Path(lib_path) if lib_path is not None else _find_library(b, _repo_root())
    lib = ctypes.CDLL(str(resolved))

    missing = [sym for sym in _WAVE5_SYMBOLS if not hasattr(lib, sym)]
    if missing:
        raise RuntimeError(
            f"Shared library {resolved} ({b}) is missing Wave 5 C-ABI symbols: {missing}"
        )

    lib.dsplab_sinc_output_frames.argtypes = [
        ctypes.c_size_t,
        ctypes.c_double,
        ctypes.c_double,
    ]
    lib.dsplab_sinc_output_frames.restype = ctypes.c_size_t

    lib.dsplab_sinc_resample_stereo.argtypes = [
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_size_t,
        ctypes.c_double,
        ctypes.c_double,
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_size_t),
    ]
    lib.dsplab_sinc_resample_stereo.restype = ctypes.c_int32

    lib.dsplab_pvoc_output_frames.argtypes = [
        ctypes.c_size_t,
        ctypes.c_double,
    ]
    lib.dsplab_pvoc_output_frames.restype = ctypes.c_size_t

    lib.dsplab_pvoc_time_stretch_stereo.argtypes = [
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_size_t,
        ctypes.c_double,
        ctypes.c_double,
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_size_t),
    ]
    lib.dsplab_pvoc_time_stretch_stereo.restype = ctypes.c_int32

    lib.dsplab_aural_measure_stereo.argtypes = [
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_size_t,
        ctypes.c_size_t,
        ctypes.c_size_t,
        ctypes.c_double,
        ctypes.POINTER(DspLabAuralMetrics),
    ]
    lib.dsplab_aural_measure_stereo.restype = ctypes.c_int32

    lib.dsplab_stem_eq_mid_side.argtypes = [
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_size_t,
        ctypes.c_double,
        ctypes.c_float,
        ctypes.c_float,
        ctypes.c_float,
        ctypes.c_float,
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
    ]
    lib.dsplab_stem_eq_mid_side.restype = ctypes.c_int32

    return lib, resolved


def _probe_backend_status(backend: BackendName) -> dict[str, Any]:
    try:
        path = _find_library(backend, _repo_root())
    except FileNotFoundError:
        return {
            "available": False,
            "path": None,
            "wave5_ready": False,
            "wave6_ready": False,
            "wave7_ready": False,
            "synth_ready": False,
            "missing_symbols": list(_WAVE5_SYMBOLS),
            "missing_wave6_symbols": list(_WAVE6_SYMBOLS),
            "missing_wave7_symbols": list(_WAVE7_SYMBOLS),
        }

    try:
        lib = ctypes.CDLL(str(path))
    except OSError as exc:
        return {
            "available": False,
            "path": str(path),
            "wave5_ready": False,
            "wave6_ready": False,
            "wave7_ready": False,
            "synth_ready": False,
            "error": str(exc),
        }

    missing = [sym for sym in _WAVE5_SYMBOLS if not hasattr(lib, sym)]
    missing_w6 = [sym for sym in _WAVE6_SYMBOLS if not hasattr(lib, sym)]
    missing_w7 = [sym for sym in _WAVE7_SYMBOLS if not hasattr(lib, sym)]
    synth_ready = hasattr(lib, "dsplab_synth_create")
    return {
        "available": True,
        "path": str(path),
        "wave5_ready": len(missing) == 0,
        "wave6_ready": synth_ready and len(missing_w6) == 0,
        "wave7_ready": synth_ready and len(missing_w7) == 0,
        "synth_ready": synth_ready,
        "missing_symbols": missing,
        "missing_wave6_symbols": missing_w6,
        "missing_wave7_symbols": missing_w7,
    }


def capabilities_list() -> dict[str, Any]:
    """Return declarative `dsplab.capabilities/v1` status for Pocket `discover_dsp_adapters()`."""
    rust_status = _probe_backend_status("rust")
    cpp_status = _probe_backend_status("cpp")

    wave5_backends = [
        name
        for name, st in (("rust", rust_status), ("cpp", cpp_status))
        if st["available"] and st["wave5_ready"]
    ]
    wave6_backends = [
        name
        for name, st in (("rust", rust_status), ("cpp", cpp_status))
        if st["available"] and st["wave6_ready"]
    ]
    wave7_backends = [
        name
        for name, st in (("rust", rust_status), ("cpp", cpp_status))
        if st["available"] and st["wave7_ready"]
    ]
    wave5_avail = len(wave5_backends) > 0
    wave6_avail = len(wave6_backends) > 0
    wave7_avail = len(wave7_backends) > 0

    profiles: dict[str, dict[str, Any]] = {
        PROFILE_SINC: {
            "profile": PROFILE_SINC,
            "kind": "resample",
            "available": wave5_avail,
            "backends": wave5_backends,
            "zero_implicit_mutation": True,
            "overwrite_refusal": True,
            "description": (
                "Kaiser-windowed (beta=8.6, 32-tap x 256-branch) polyphase sinc stereo resampler "
                "with linear-phase delay compensation and zero ffmpeg dependency."
            ),
        },
        PROFILE_PVOC_TRANSIENT: {
            "profile": PROFILE_PVOC_TRANSIENT,
            "kind": "time_stretch",
            "available": wave5_avail,
            "backends": wave5_backends,
            "zero_implicit_mutation": True,
            "overwrite_refusal": True,
            "description": (
                "Identity-phase-locked transient-preserving phase-vocoder stereo time-stretcher "
                "with integer-bar pre-roll quantization and dense warp markers."
            ),
        },
        PROFILE_AURAL_MEASURE: {
            "profile": PROFILE_AURAL_MEASURE,
            "kind": "measurement",
            "evidence_kind": "measurement",
            "available": wave5_avail,
            "backends": wave5_backends,
            "read_only": True,
            "description": (
                "ITU-R BS.1770-4 gated loudness (LUFS), 4x polyphase FIR inter-sample True-Peak "
                "(dBTP), and 512-pt Hann STFT spectral centroid/flux over [start_frame, end_frame)."
            ),
        },
        PROFILE_STEM_EQ: {
            "profile": PROFILE_STEM_EQ,
            "kind": "stem_eq",
            "available": wave5_avail,
            "backends": wave5_backends,
            "zero_implicit_mutation": True,
            "overwrite_refusal": True,
            "description": (
                "Zero-phase forward-backward SVF Mid-Side stem isolator and highpass/lowpass EQ."
            ),
        },
        PROFILE_REFERENCE: {
            "profile": PROFILE_REFERENCE,
            "kind": "reference_render",
            "available": wave6_avail,
            "wave6_ready": wave6_avail,
            "backends": wave6_backends,
            "gates_supported": ["E3", "E4", "E5", "E6", "E7"],
            "zero_implicit_mutation": True,
            "overwrite_refusal": True,
            "description": (
                "Deterministic multi-timbral reference synth, MPE member-channel expression, "
                "sample-accurate event scheduler, sample-zone pad bus, and 2-in/2-out stereo FX renderer."
            ),
        },
        PROFILE_TRANSPORT_E9: {
            "profile": PROFILE_TRANSPORT_E9,
            "kind": "musical_transport",
            "available": wave7_avail,
            "wave7_ready": wave7_avail,
            "backends": wave7_backends,
            "gates_supported": ["E9"],
            "rt_safe": True,
            "description": (
                "Zero-drift integer rational dual-clock musical transport with bar-quantized "
                "sub-block pattern handoff, live human MIDI takeover, and fault-injected E9 overload recovery."
            ),
        },
        PROFILE_CLASP_WORKBENCH: {
            "profile": PROFILE_CLASP_WORKBENCH,
            "kind": "clasp_workbench",
            "available": wave6_avail,
            "wave6_ready": wave6_avail,
            "wave7_ready": wave7_avail,
            "backends": wave6_backends,
            "zero_implicit_mutation": True,
            "overwrite_refusal": True,
            "mandatory_render_seal": True,
            "description": (
                "Loopback-only Clasp gateway and WASM voicing/pad-kit audition workbench with "
                "COOP/COEP SharedArrayBuffer isolation, idempotent request_id journaling, and "
                "mandatory dsplab_reference/v1 offline render sealing before human listening reports."
            ),
        },
    }

    return {
        "schema": SCHEMA_CAPABILITIES,
        "available": wave5_avail or wave6_avail or wave7_avail,
        "wave7_ready": wave7_avail,
        "backends": {
            "rust": rust_status,
            "cpp": cpp_status,
        },
        "profile_ids": list(profiles.keys()),
        "profiles": profiles,
    }


def _check_non_overwriting_paths(
    input_path: str | Path,
    output_path: str | Path,
) -> tuple[Path, Path]:
    in_p = Path(input_path)
    out_p = Path(output_path)
    if not in_p.is_file():
        raise FileNotFoundError(f"Input WAV file does not exist: {in_p}")
    if out_p.exists():
        raise FileExistsError(f"Refusing to overwrite existing output_path: {out_p}")
    if in_p.resolve() == out_p.resolve():
        raise FileExistsError(f"output_path resolves to input_path: {out_p}")
    return in_p, out_p


def _decode_frames_to_stereo_f32(
    raw_data: bytes,
    num_channels: int,
    sampwidth: int,
    audio_format: int,
) -> tuple[array.array, array.array]:
    """Decode interleaved PCM (format 1) or IEEE float (format 3) WAV bytes to stereo float32."""
    if num_channels < 1:
        raise ValueError(f"Invalid WAV channel count: {num_channels}")
    frame_bytes = num_channels * sampwidth
    if frame_bytes <= 0 or len(raw_data) % frame_bytes != 0:
        raise ValueError("Corrupt WAV data chunk alignment")
    num_frames = len(raw_data) // frame_bytes
    if num_frames == 0:
        return array.array("f"), array.array("f")

    total_samples = num_frames * num_channels
    samples_f: list[float] | array.array | tuple[float, ...]

    if audio_format == 1:  # Integer PCM
        if sampwidth == 1:
            samples_f = [(b - 128) / 128.0 for b in raw_data]
        elif sampwidth == 2:
            pcm16 = array.array("h")
            pcm16.frombytes(raw_data)
            if sys.byteorder != "little":
                pcm16.byteswap()
            inv = 1.0 / 32768.0
            samples_f = [s * inv for s in pcm16]
        elif sampwidth == 3:
            inv = 1.0 / 8388608.0
            vals: list[float] = []
            for idx in range(0, len(raw_data), 3):
                v = raw_data[idx] | (raw_data[idx + 1] << 8) | (raw_data[idx + 2] << 16)
                if v & 0x800000:
                    v -= 0x1000000
                vals.append(v * inv)
            samples_f = vals
        elif sampwidth == 4:
            pcm32 = struct.unpack(f"<{total_samples}i", raw_data)
            inv = 1.0 / 2147483648.0
            samples_f = [s * inv for s in pcm32]
        else:
            raise ValueError(f"Unsupported PCM sample width: {sampwidth} bytes")
    elif audio_format == 3:  # IEEE Float
        if sampwidth == 4:
            f32 = array.array("f")
            f32.frombytes(raw_data)
            if sys.byteorder != "little":
                f32.byteswap()
            samples_f = f32
        elif sampwidth == 8:
            samples_f = struct.unpack(f"<{total_samples}d", raw_data)
        else:
            raise ValueError(f"Unsupported IEEE float sample width: {sampwidth} bytes")
    else:
        raise ValueError(f"Unsupported WAV format tag: {audio_format}")

    if num_channels == 1:
        left = array.array("f", samples_f)
        right = array.array("f", left)
        return left, right

    if num_channels == 2:
        left = array.array("f", samples_f[0::2])
        right = array.array("f", samples_f[1::2])
        return left, right

    left = array.array("f", samples_f[0::num_channels])
    right = array.array("f", samples_f[1::num_channels])
    return left, right


def _read_wav_stereo_f32(path: Path) -> tuple[array.array, array.array, int]:
    """Read 16/24/32-bit PCM (via stdlib `wave`) or IEEE float32/64 RIFF/WAVE into stereo f32."""
    try:
        with wave.open(str(path), "rb") as wf:
            n_ch = wf.getnchannels()
            sw = wf.getsampwidth()
            sr = wf.getframerate()
            n_frames = wf.getnframes()
            raw = wf.readframes(n_frames)
        left, right = _decode_frames_to_stereo_f32(raw, n_ch, sw, audio_format=1)
        return left, right, int(sr)
    except wave.Error:
        pass

    # Fallback RIFF parser for IEEE float WAV (format tag 3) or WAVE_FORMAT_EXTENSIBLE (0xFFFE)
    blob = path.read_bytes()
    if len(blob) < 44 or blob[:4] != b"RIFF" or blob[8:12] != b"WAVE":
        raise ValueError(f"Not a valid RIFF/WAVE file: {path}")

    pos = 12
    audio_fmt: int | None = None
    n_ch = 0
    sr = 0
    bits_per_sample = 0
    data_bytes: bytes | None = None

    while pos + 8 <= len(blob):
        chunk_id = blob[pos : pos + 4]
        (chunk_size,) = struct.unpack_from("<I", blob, pos + 4)
        body_start = pos + 8
        body_end = min(len(blob), body_start + chunk_size)
        if chunk_id == b"fmt ":
            if chunk_size < 16:
                raise ValueError(f"Invalid fmt chunk in {path}")
            fmt_tag, n_ch, sr, _byte_rate, _align, bits_per_sample = struct.unpack_from(
                "<HHIIHH", blob, body_start
            )
            if fmt_tag == 0xFFFE and chunk_size >= 40:
                (sub_tag,) = struct.unpack_from("<H", blob, body_start + 24)
                audio_fmt = sub_tag
            else:
                audio_fmt = fmt_tag
        elif chunk_id == b"data":
            data_bytes = blob[body_start:body_end]
            if audio_fmt is not None:
                break
        pos = body_start + chunk_size + (chunk_size & 1)

    if audio_fmt is None or data_bytes is None or bits_per_sample <= 0:
        raise ValueError(f"Incomplete WAV fmt/data chunks in {path}")

    left, right = _decode_frames_to_stereo_f32(
        data_bytes, n_ch, bits_per_sample // 8, audio_format=audio_fmt
    )
    return left, right, int(sr)


def _write_wav_stereo_pcm16_exclusive(
    output_path: Path,
    left: Sequence[float] | array.array,
    right: Sequence[float] | array.array,
    sample_rate: int,
) -> None:
    """Write stereo 16-bit PCM WAV via stdlib `wave` using exclusive `xb` creation."""
    if sample_rate <= 0:
        raise ValueError(f"sample_rate must be positive, got {sample_rate}")
    if len(left) != len(right):
        raise ValueError(f"Stereo channel length mismatch: {len(left)} != {len(right)}")
    if output_path.exists():
        raise FileExistsError(f"Refusing to overwrite existing output_path: {output_path}")

    output_path.parent.mkdir(parents=True, exist_ok=True)
    pcm = array.array("h")
    for l_val, r_val in zip(left, right):
        if not (math.isfinite(l_val) and math.isfinite(r_val)):
            raise ValueError("Refusing to write non-finite NaN/Inf audio samples")
        ql = int(round(l_val * 32768.0))
        qr = int(round(r_val * 32768.0))
        if ql < -32768:
            ql = -32768
        elif ql > 32767:
            ql = 32767
        if qr < -32768:
            qr = -32768
        elif qr > 32767:
            qr = 32767
        pcm.append(ql)
        pcm.append(qr)

    if sys.byteorder != "little":
        pcm.byteswap()

    with output_path.open("xb") as raw_fp:
        with wave.open(raw_fp, "wb") as wf:
            wf.setnchannels(2)
            wf.setsampwidth(2)
            wf.setframerate(int(sample_rate))
            wf.writeframes(pcm.tobytes())


def _sinc_resample_buffers(
    lib: ctypes.CDLL,
    in_l: array.array,
    in_r: array.array,
    src_sr: float,
    target_sr: float,
) -> tuple[array.array, array.array]:
    in_frames = len(in_l)
    if in_frames != len(in_r):
        raise ValueError(f"Stereo buffer mismatch: {in_frames} != {len(in_r)}")
    if in_frames == 0:
        raise ValueError("Input audio contains 0 frames")

    expected_out = int(
        lib.dsplab_sinc_output_frames(
            ctypes.c_size_t(in_frames),
            ctypes.c_double(src_sr),
            ctypes.c_double(target_sr),
        )
    )
    out_cap = max(1, expected_out)
    out_l = array.array("f", [0.0]) * out_cap
    out_r = array.array("f", [0.0]) * out_cap
    out_written = ctypes.c_size_t(0)

    rc = int(
        lib.dsplab_sinc_resample_stereo(
            _f32_ptr(in_l),
            _f32_ptr(in_r),
            ctypes.c_size_t(in_frames),
            ctypes.c_double(src_sr),
            ctypes.c_double(target_sr),
            _f32_ptr(out_l),
            _f32_ptr(out_r),
            ctypes.c_size_t(out_cap),
            ctypes.byref(out_written),
        )
    )
    if rc != 0:
        raise RuntimeError(f"dsplab_sinc_resample_stereo failed with error code {rc}")
    written = int(out_written.value)
    if written < out_cap:
        del out_l[written:]
        del out_r[written:]
    return out_l, out_r


def _pvoc_stretch_buffers(
    lib: ctypes.CDLL,
    in_l: array.array,
    in_r: array.array,
    sample_rate: float,
    stretch_ratio: float,
) -> tuple[array.array, array.array]:
    in_frames = len(in_l)
    if in_frames != len(in_r):
        raise ValueError(f"Stereo buffer mismatch: {in_frames} != {len(in_r)}")
    if in_frames == 0:
        raise ValueError("Input slice contains 0 frames")

    expected_out = int(
        lib.dsplab_pvoc_output_frames(
            ctypes.c_size_t(in_frames),
            ctypes.c_double(stretch_ratio),
        )
    )
    out_cap = max(1, expected_out)
    out_l = array.array("f", [0.0]) * out_cap
    out_r = array.array("f", [0.0]) * out_cap
    out_written = ctypes.c_size_t(0)

    rc = int(
        lib.dsplab_pvoc_time_stretch_stereo(
            _f32_ptr(in_l),
            _f32_ptr(in_r),
            ctypes.c_size_t(in_frames),
            ctypes.c_double(sample_rate),
            ctypes.c_double(stretch_ratio),
            _f32_ptr(out_l),
            _f32_ptr(out_r),
            ctypes.c_size_t(out_cap),
            ctypes.byref(out_written),
        )
    )
    if rc != 0:
        raise RuntimeError(f"dsplab_pvoc_time_stretch_stereo failed with error code {rc}")
    written = int(out_written.value)
    if written < out_cap:
        del out_l[written:]
        del out_r[written:]
    return out_l, out_r


def quantized_pre_roll_beats(
    preferred_pre_beats: float,
    beats_per_bar: int = 4,
) -> int:
    """Quantize a preferred pre-roll beat span down to an exact integer number of bars.

    Preserves Pocket's Bar-1 Beat-1 parity contract so any pre-roll offset is an
    exact non-negative integer multiple of `beats_per_bar`.
    """
    if isinstance(preferred_pre_beats, bool) or not isinstance(preferred_pre_beats, (int, float)):
        raise ValueError("preferred_pre_beats must be a finite number")
    if not math.isfinite(preferred_pre_beats) or float(preferred_pre_beats) < 0.0:
        raise ValueError("preferred_pre_beats must be a finite non-negative number")
    if isinstance(beats_per_bar, bool) or not isinstance(beats_per_bar, int) or beats_per_bar < 1:
        raise ValueError("beats_per_bar must be a positive integer")

    whole_beats = int(math.floor(float(preferred_pre_beats) + 1e-9))
    return (whole_beats // beats_per_bar) * beats_per_bar


def build_preroll_warp_markers(
    pre_beats: float,
    duration_beats: float,
    target_bpm: float,
    *,
    step_beats: float = 1.0,
    sample_rate: float | None = None,
) -> list[dict[str, Any]]:
    """Build dense piecewise warp markers anchored bit-exactly at `beat_time == pre_beats`."""
    for name, val in (
        ("pre_beats", pre_beats),
        ("duration_beats", duration_beats),
        ("target_bpm", target_bpm),
        ("step_beats", step_beats),
    ):
        if isinstance(val, bool) or not isinstance(val, (int, float)) or not math.isfinite(val):
            raise ValueError(f"{name} must be a finite number")

    pb = float(pre_beats)
    dur = float(duration_beats)
    bpm = float(target_bpm)
    step = float(step_beats)

    if pb < 0.0:
        raise ValueError("pre_beats must be >= 0")
    if dur <= 0.0:
        raise ValueError("duration_beats must be > 0")
    if bpm <= 0.0:
        raise ValueError("target_bpm must be > 0")
    if step <= 0.0:
        raise ValueError("step_beats must be > 0")

    spb = 60.0 / bpm
    total_beats = pb + dur

    beat_grid: list[float] = [0.0]
    if pb > 1e-6:
        b = step
        while b < pb - 1e-6:
            beat_grid.append(b)
            b += step
        beat_grid.append(pb)

    b = pb + step
    while b < total_beats - 1e-6:
        beat_grid.append(b)
        b += step
    if total_beats > beat_grid[-1] + 1e-6:
        beat_grid.append(total_beats)

    markers: list[dict[str, Any]] = []
    for beat_val in beat_grid:
        if markers and beat_val <= float(markers[-1]["beat_time"]) + 1e-7:
            continue
        sec_val = beat_val * spb
        entry: dict[str, Any] = {
            "sec_time": round(sec_val, 8),
            "beat_time": round(beat_val, 8),
            "arrangement_qn": round(beat_val - pb, 8),
            "is_anchor": abs(beat_val - pb) <= 1e-7,
        }
        if sample_rate is not None:
            entry["source_frame"] = int(round(sec_val * float(sample_rate)))
        markers.append(entry)

    if len(markers) < 2:
        end_sec = total_beats * spb
        first: dict[str, Any] = {
            "sec_time": 0.0,
            "beat_time": 0.0,
            "arrangement_qn": round(-pb, 8),
            "is_anchor": abs(pb) <= 1e-7,
        }
        last: dict[str, Any] = {
            "sec_time": round(end_sec, 8),
            "beat_time": round(total_beats, 8),
            "arrangement_qn": round(dur, 8),
            "is_anchor": False,
        }
        if sample_rate is not None:
            first["source_frame"] = 0
            last["source_frame"] = int(round(end_sec * float(sample_rate)))
        markers = [first, last]

    return markers


def resample_wav(
    input_path: str | Path,
    output_path: str | Path,
    target_sr: int,
    backend: BackendName = "rust",
) -> dict[str, Any]:
    """Resample a WAV file to a fresh 16-bit PCM WAV using `dsplab_sinc/v1` (refuses overwrite)."""
    if isinstance(target_sr, bool) or not isinstance(target_sr, int) or target_sr <= 0:
        raise ValueError(f"target_sr must be a positive integer, got {target_sr!r}")
    b = _validate_backend(backend)
    in_p, out_p = _check_non_overwriting_paths(input_path, output_path)
    lib, _ = _load_wave5_lib(b)

    input_sha256 = _sha256_file(in_p)
    in_l, in_r, src_sr = _read_wav_stereo_f32(in_p)
    in_frames = len(in_l)
    if in_frames == 0:
        raise ValueError(f"Input WAV contains 0 frames: {in_p}")

    out_l, out_r = _sinc_resample_buffers(lib, in_l, in_r, float(src_sr), float(target_sr))
    _write_wav_stereo_pcm16_exclusive(out_p, out_l, out_r, int(target_sr))
    output_sha256 = _sha256_file(out_p)

    return {
        "schema": SCHEMA_RESAMPLE,
        "profile": PROFILE_SINC,
        "backend": b,
        "input_path": str(in_p),
        "output_path": str(out_p),
        "input_sha256": input_sha256,
        "output_sha256": output_sha256,
        "src_sr": int(src_sr),
        "target_sr": int(target_sr),
        "input_frames": int(in_frames),
        "output_frames": len(out_l),
        "channels": 2,
        "human_listening": "not_performed",
    }


def warp_wav_with_preroll(
    input_path: str | Path,
    output_path: str | Path,
    src_bpm: float,
    target_bpm: float,
    start_sec: float = 0.0,
    duration_beats: float | None = None,
    preferred_pre_beats: float = 8.0,
    beats_per_bar: int = 4,
    target_sr: int | None = None,
    backend: BackendName = "rust",
) -> dict[str, Any]:
    """Slice with integer-bar pre-roll, phase-vocoder time-stretch, and write a sealed new WAV."""
    for name, val in (("src_bpm", src_bpm), ("target_bpm", target_bpm)):
        if isinstance(val, bool) or not isinstance(val, (int, float)) or not math.isfinite(val) or float(val) <= 0.0:
            raise ValueError(f"{name} must be a positive finite number, got {val!r}")
    if isinstance(start_sec, bool) or not isinstance(start_sec, (int, float)) or not math.isfinite(start_sec) or float(start_sec) < 0.0:
        raise ValueError(f"start_sec must be a non-negative finite number, got {start_sec!r}")
    if duration_beats is not None:
        if (
            isinstance(duration_beats, bool)
            or not isinstance(duration_beats, (int, float))
            or not math.isfinite(duration_beats)
            or float(duration_beats) <= 0.0
        ):
            raise ValueError(f"duration_beats must be positive when provided, got {duration_beats!r}")
    if target_sr is not None:
        if isinstance(target_sr, bool) or not isinstance(target_sr, int) or target_sr <= 0:
            raise ValueError(f"target_sr must be a positive integer when provided, got {target_sr!r}")

    b = _validate_backend(backend)
    in_p, out_p = _check_non_overwriting_paths(input_path, output_path)
    lib, _ = _load_wave5_lib(b)

    input_sha256 = _sha256_file(in_p)
    pcm_l, pcm_r, src_sr = _read_wav_stereo_f32(in_p)
    total_frames = len(pcm_l)
    if total_frames == 0:
        raise ValueError(f"Input WAV contains 0 frames: {in_p}")

    src_spb = 60.0 / float(src_bpm)
    available_pre_beats = float(start_sec) / src_spb
    capped_pref_beats = min(float(preferred_pre_beats), available_pre_beats + 1e-9)
    pre_roll_beats = quantized_pre_roll_beats(max(0.0, capped_pref_beats), beats_per_bar)

    pre_roll_sec = float(pre_roll_beats) * src_spb
    read_start_sec = max(0.0, float(start_sec) - pre_roll_sec)
    slice_start_frame = max(0, min(total_frames, int(round(read_start_sec * src_sr))))
    anchor_frame = max(slice_start_frame, min(total_frames, int(round(float(start_sec) * src_sr))))

    if duration_beats is not None:
        body_src_frames = max(1, int(round(float(duration_beats) * src_spb * src_sr)))
        slice_end_frame = min(total_frames, anchor_frame + body_src_frames)
    else:
        slice_end_frame = total_frames

    if slice_end_frame <= slice_start_frame:
        raise ValueError(
            f"Requested slice [{slice_start_frame}, {slice_end_frame}) is empty for {total_frames}-frame input"
        )

    sub_l = pcm_l[slice_start_frame:slice_end_frame]
    sub_r = pcm_r[slice_start_frame:slice_end_frame]

    # Slowing down (120 -> 96 BPM) lengthens audio by 120/96 = 1.25;
    # speeding up (120 -> 150 BPM) shortens audio by 120/150 = 0.80.
    stretch_ratio = float(src_bpm) / float(target_bpm)
    warped_l, warped_r = _pvoc_stretch_buffers(lib, sub_l, sub_r, float(src_sr), stretch_ratio)

    final_sr = int(target_sr) if target_sr is not None else int(src_sr)
    did_resample = final_sr != int(src_sr)
    if did_resample:
        warped_l, warped_r = _sinc_resample_buffers(
            lib, warped_l, warped_r, float(src_sr), float(final_sr)
        )

    _write_wav_stereo_pcm16_exclusive(out_p, warped_l, warped_r, final_sr)
    output_sha256 = _sha256_file(out_p)

    target_spb = 60.0 / float(target_bpm)
    out_total_beats = (len(warped_l) / float(final_sr)) / target_spb
    effective_body_beats = max(1e-3, out_total_beats - float(pre_roll_beats))
    warp_markers = build_preroll_warp_markers(
        float(pre_roll_beats),
        effective_body_beats,
        float(target_bpm),
        sample_rate=float(final_sr),
    )

    return {
        "schema": SCHEMA_PREROLL_WARP,
        "profile": PROFILE_PVOC_TRANSIENT,
        "resample_profile": PROFILE_SINC if did_resample else None,
        "backend": b,
        "input_path": str(in_p),
        "output_path": str(out_p),
        "input_sha256": input_sha256,
        "output_sha256": output_sha256,
        "src_bpm": float(src_bpm),
        "target_bpm": float(target_bpm),
        "stretch_ratio": stretch_ratio,
        "src_sr": int(src_sr),
        "target_sr": int(final_sr),
        "slice_start_frame": int(slice_start_frame),
        "slice_end_frame": int(slice_end_frame),
        "input_frames": len(sub_l),
        "output_frames": len(warped_l),
        "pre_roll_beats": int(pre_roll_beats),
        "beats_per_bar": int(beats_per_bar),
        "warp_markers": warp_markers,
        "human_listening": "not_performed",
    }


def measure_aural_buffers(
    in_l: Sequence[float] | array.array,
    in_r: Sequence[float] | array.array,
    sample_rate: float,
    start_frame: int = 0,
    end_frame: int | None = None,
    backend: BackendName = "rust",
) -> dict[str, Any]:
    """Run BS.1770-4 LUFS, 4x True-Peak dBTP, and STFT spectral measurements on `[start_frame, end_frame)`."""
    if isinstance(sample_rate, bool) or not isinstance(sample_rate, (int, float)) or not math.isfinite(sample_rate) or float(sample_rate) <= 0.0:
        raise ValueError(f"sample_rate must be a positive finite number, got {sample_rate!r}")
    b = _validate_backend(backend)
    buf_l = _to_f32_array(in_l)
    buf_r = _to_f32_array(in_r)
    total_frames = len(buf_l)
    if total_frames != len(buf_r):
        raise ValueError(f"Stereo buffer length mismatch: {total_frames} != {len(buf_r)}")
    if total_frames == 0:
        raise ValueError("Cannot measure empty 0-frame stereo buffer")

    s_frame = int(start_frame)
    e_frame = total_frames if end_frame is None else int(end_frame)
    if s_frame < 0 or e_frame <= s_frame or e_frame > total_frames:
        raise ValueError(
            f"Invalid half-open interval [{s_frame}, {e_frame}) for total_frames={total_frames}"
        )

    lib, _ = _load_wave5_lib(b)
    metrics = DspLabAuralMetrics()
    rc = int(
        lib.dsplab_aural_measure_stereo(
            _f32_ptr(buf_l),
            _f32_ptr(buf_r),
            ctypes.c_size_t(total_frames),
            ctypes.c_size_t(s_frame),
            ctypes.c_size_t(e_frame),
            ctypes.c_double(float(sample_rate)),
            ctypes.byref(metrics),
        )
    )
    if rc != 0:
        raise RuntimeError(f"dsplab_aural_measure_stereo failed with error code {rc}")

    return {
        "schema": SCHEMA_AURAL_MEASUREMENT,
        "profile": PROFILE_AURAL_MEASURE,
        "backend": b,
        "evidence_kind": "measurement",
        "coverage": {
            "start_frame": int(metrics.analyzed_start_frame),
            "end_frame": int(metrics.analyzed_end_frame),
            "sample_rate_hz": float(sample_rate),
        },
        "integrated_lufs": float(metrics.integrated_lufs),
        "max_momentary_lufs": float(metrics.max_momentary_lufs),
        "max_short_term_lufs": float(metrics.max_short_term_lufs),
        "true_peak_dbtp": float(metrics.true_peak_dbtp),
        "true_peak_frame": int(metrics.true_peak_frame),
        "spectral_centroid_hz": float(metrics.spectral_centroid_hz),
        "mean_spectral_flux": float(metrics.mean_spectral_flux),
    }


def measure_aural_wav(
    input_path: str | Path,
    start_frame: int = 0,
    end_frame: int | None = None,
    backend: BackendName = "rust",
) -> dict[str, Any]:
    """Measure BS.1770-4 LUFS, 4x True-Peak dBTP, and STFT metrics over `[start_frame, end_frame)` of a WAV."""
    in_p = Path(input_path)
    if not in_p.is_file():
        raise FileNotFoundError(f"Input WAV file does not exist: {in_p}")
    input_sha256 = _sha256_file(in_p)
    buf_l, buf_r, sr = _read_wav_stereo_f32(in_p)
    result = measure_aural_buffers(
        buf_l,
        buf_r,
        float(sr),
        start_frame=start_frame,
        end_frame=end_frame,
        backend=backend,
    )
    result["input_path"] = str(in_p)
    result["input_sha256"] = input_sha256
    return result


def extract_stem_mid_side_eq(
    input_path: str | Path,
    output_path: str | Path,
    hp_hz: float = 0.0,
    lp_hz: float = 0.0,
    mid_gain: float = 1.0,
    side_gain: float = 0.0,
    backend: BackendName = "rust",
) -> dict[str, Any]:
    """Run zero-phase Mid-Side stem EQ on `input_path` and write a fresh WAV to `output_path`."""
    for name, val in (
        ("hp_hz", hp_hz),
        ("lp_hz", lp_hz),
        ("mid_gain", mid_gain),
        ("side_gain", side_gain),
    ):
        if isinstance(val, bool) or not isinstance(val, (int, float)) or not math.isfinite(val):
            raise ValueError(f"{name} must be a finite number, got {val!r}")

    b = _validate_backend(backend)
    in_p, out_p = _check_non_overwriting_paths(input_path, output_path)
    lib, _ = _load_wave5_lib(b)

    input_sha256 = _sha256_file(in_p)
    in_l, in_r, sr = _read_wav_stereo_f32(in_p)
    num_frames = len(in_l)
    if num_frames == 0:
        raise ValueError(f"Input WAV contains 0 frames: {in_p}")

    out_l = array.array("f", [0.0]) * num_frames
    out_r = array.array("f", [0.0]) * num_frames

    rc = int(
        lib.dsplab_stem_eq_mid_side(
            _f32_ptr(in_l),
            _f32_ptr(in_r),
            ctypes.c_size_t(num_frames),
            ctypes.c_double(float(sr)),
            ctypes.c_float(float(hp_hz)),
            ctypes.c_float(float(lp_hz)),
            ctypes.c_float(float(mid_gain)),
            ctypes.c_float(float(side_gain)),
            _f32_ptr(out_l),
            _f32_ptr(out_r),
        )
    )
    if rc != 0:
        raise RuntimeError(f"dsplab_stem_eq_mid_side failed with error code {rc}")

    _write_wav_stereo_pcm16_exclusive(out_p, out_l, out_r, int(sr))
    output_sha256 = _sha256_file(out_p)

    return {
        "schema": SCHEMA_STEM_EQ,
        "profile": PROFILE_STEM_EQ,
        "backend": b,
        "input_path": str(in_p),
        "output_path": str(out_p),
        "input_sha256": input_sha256,
        "output_sha256": output_sha256,
        "sample_rate": int(sr),
        "frames": int(num_frames),
        "channels": 2,
        "hp_hz": float(hp_hz),
        "lp_hz": float(lp_hz),
        "mid_gain": float(mid_gain),
        "side_gain": float(side_gain),
        "human_listening": "not_performed",
    }
