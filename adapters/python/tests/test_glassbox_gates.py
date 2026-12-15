from __future__ import annotations

from fractions import Fraction
import json
import math
from pathlib import Path
import sys
import tempfile
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from dsplab_py import (
    DSPLAB_EVT_CH_EXPR,
    DSPLAB_EVT_NOTE_OFF_CH,
    DSPLAB_EVT_NOTE_ON_CH,
    DSPLAB_EVT_PARAM_SET,
    DSPLAB_EVT_SEEK_FLUSH,
    DSPLAB_EVT_SUSTAIN,
    DspLabPresetSnapshot,
    DspLabScheduledEvent,
    FxBypassBit,
    FxParamId,
    PROFILE_REFERENCE,
    ParamId,
    PolySynthEngine,
    SCHEMA_MIDI_REFERENCE_COMPARE,
    SCHEMA_MIDI_REFERENCE_RENDER,
    StereoFxEngine,
    capabilities_list,
    fx_get_bypass_mask,
    fx_set_bypass_mask,
    load_preset,
    load_wave6_lib,
    make_scheduled_event,
    measure_aural_buffers,
    midi_reference_compare_wavs,
    midi_reference_render_wav,
    param_norm_to_phys,
    param_phys_to_norm,
    preset_dict_to_snapshot,
    qn_to_frame,
    snapshot_to_preset_dict,
    synth_export_snapshot,
    synth_get_param,
    synth_import_snapshot,
    synth_render_events,
)
from dsplab_py.pocket_adapters import _read_wav_stereo_f32

REPO_ROOT = Path(__file__).resolve().parents[3]
PRESETS_DIR = REPO_ROOT / "presets"


def _check_finite_and_stats(buf_l, buf_r) -> tuple[float, float]:
    """Return `(peak, rms)` while asserting all stereo samples are finite."""
    assert len(buf_l) == len(buf_r), f"Stereo length mismatch: {len(buf_l)} != {len(buf_r)}"
    peak = 0.0
    energy = 0.0
    for l_val, r_val in zip(buf_l, buf_r):
        assert math.isfinite(l_val) and math.isfinite(r_val), f"Non-finite sample: ({l_val}, {r_val})"
        peak = max(peak, abs(l_val), abs(r_val))
        energy += 0.5 * (l_val * l_val + r_val * r_val)
    rms = math.sqrt(energy / max(1, len(buf_l)))
    return peak, rms


def _dft_tone_amplitude(samples, sr: float, freq_hz: float) -> float:
    """Compute exact normalized Hann-windowed DFT amplitude at `freq_hz`."""
    n = len(samples)
    assert n > 0
    omega = 2.0 * math.pi * freq_hz / sr
    re = 0.0
    im = 0.0
    win_sum = 0.0
    two_pi_over_nm1 = 2.0 * math.pi / max(1, n - 1)
    for i, x in enumerate(samples):
        w = 0.5 - 0.5 * math.cos(two_pi_over_nm1 * i)
        xw = x * w
        ang = omega * i
        re += xw * math.cos(ang)
        im -= xw * math.sin(ang)
        win_sum += w
    return 2.0 * math.hypot(re, im) / max(1e-12, win_sum)


def test_gate_e3_parameter_descriptors_and_aural_readback() -> dict[str, Any]:
    """Gate E3: All 19 params 0..18 closed-form round-trip, C++/Rust parity, readback & AURAL centroid."""
    lib_rust, _ = load_wave6_lib("rust")
    lib_cpp, _ = load_wave6_lib("cpp")

    stepped_canonical_norms: dict[int, list[float]] = {
        int(ParamId.WAVEFORM): [0.0, 0.5, 1.0],
        int(ParamId.FILTER_TYPE): [0.0, 1.0],
        int(ParamId.UNISON_VOICES): [k / 6.0 for k in range(7)],
    }
    continuous_norms = [0.0, 0.08, 0.20, 0.25, 0.37, 0.50, 0.63, 0.75, 0.88, 1.0]
    dense_norms = [i / 20.0 for i in range(21)]

    max_roundtrip_err = 0.0
    max_parity_err = 0.0

    for pid in range(19):
        # 1. C++ vs Rust closed-form norm_to_phys & phys_to_norm parity across dense [0, 1] grid
        for n in dense_norms:
            p_r = param_norm_to_phys(pid, n, lib=lib_rust)
            p_c = param_norm_to_phys(pid, n, lib=lib_cpp)
            assert math.isfinite(p_r) and math.isfinite(p_c)
            rel_scale = max(1.0, abs(p_r), abs(p_c))
            diff_p = abs(p_r - p_c) / rel_scale
            max_parity_err = max(max_parity_err, diff_p)
            assert diff_p < 1e-5, (
                f"Gate E3 C++ vs Rust norm_to_phys diverged for param {pid} @ norm={n}: "
                f"rust={p_r}, cpp={p_c}"
            )

            n_back_r = param_phys_to_norm(pid, p_r, lib=lib_rust)
            n_back_c = param_phys_to_norm(pid, p_c, lib=lib_cpp)
            diff_n = abs(n_back_r - n_back_c)
            max_parity_err = max(max_parity_err, diff_n)
            assert diff_n < 1e-5, (
                f"Gate E3 C++ vs Rust phys_to_norm diverged for param {pid}: "
                f"rust={n_back_r}, cpp={n_back_c}"
            )

            # Every mapped physical value must satisfy phys -> norm -> phys idempotence < 1e-5
            for b_name, lib_h in (("rust", lib_rust), ("cpp", lib_cpp)):
                p_orig = param_norm_to_phys(pid, n, lib=lib_h)
                n_mid = param_phys_to_norm(pid, p_orig, lib=lib_h)
                p_rt = param_norm_to_phys(pid, n_mid, lib=lib_h)
                assert abs(p_rt - p_orig) / max(1.0, abs(p_orig)) < 1e-5, (
                    f"Gate E3 phys->norm->phys failed on {b_name} param {pid}: {p_orig} -> {p_rt}"
                )

        # 2. Exact norm -> phys -> norm round-trip (< 1e-5) across domain grid
        test_norms = stepped_canonical_norms.get(pid, continuous_norms)
        for b_name, lib_h in (("rust", lib_rust), ("cpp", lib_cpp)):
            for n in test_norms:
                phys = param_norm_to_phys(pid, n, lib=lib_h)
                rt_norm = param_phys_to_norm(pid, phys, lib=lib_h)
                err = abs(rt_norm - n)
                max_roundtrip_err = max(max_roundtrip_err, err)
                assert err < 1e-5, (
                    f"Gate E3 norm->phys->norm round-trip failed on {b_name} param {pid} @ norm={n}: "
                    f"phys={phys}, rt_norm={rt_norm}, err={err:.3e}"
                )

    # 3. Exact dsplab_synth_set_param -> dsplab_synth_get_param readback for all 19 parameters
    max_readback_err = 0.0
    for backend in ("rust", "cpp"):
        lib_h = lib_rust if backend == "rust" else lib_cpp
        with PolySynthEngine(sample_rate=48_000.0, backend=backend) as synth:
            for pid in range(19):
                target_norm = stepped_canonical_norms[pid][-1] if pid in stepped_canonical_norms else 0.62
                target_phys = param_norm_to_phys(pid, target_norm, lib=lib_h)
                synth.set_param(ParamId(pid), target_phys)
                got_phys = synth_get_param(synth, pid)
                err = abs(got_phys - target_phys)
                max_readback_err = max(max_readback_err, err)
                assert err < 1e-5, (
                    f"Gate E3 dsplab_synth_get_param mismatch on {backend} param {pid}: "
                    f"expected {target_phys}, got {got_phys}"
                )

    # 4. Acoustic AURAL measurement verification: norm cutoff 0.25 -> 0.75 raises spectral_centroid_hz
    sr = 48_000.0
    frames = 38_400  # 0.8 s steady sawtooth chord
    centroids: dict[str, tuple[float, float]] = {}
    for backend in ("rust", "cpp"):
        lib_h = lib_rust if backend == "rust" else lib_cpp
        cutoff_low = param_norm_to_phys(ParamId.CUTOFF_HZ, 0.25, lib=lib_h)
        cutoff_high = param_norm_to_phys(ParamId.CUTOFF_HZ, 0.75, lib=lib_h)
        assert cutoff_high > cutoff_low * 10.0

        measured_pair: list[float] = []
        for cutoff_hz in (cutoff_low, cutoff_high):
            with PolySynthEngine(sample_rate=sr, backend=backend) as synth:
                synth.set_param(ParamId.WAVEFORM, 1.0)  # Saw
                synth.set_param(ParamId.FILTER_TYPE, 0.0)
                synth.set_param(ParamId.CUTOFF_HZ, cutoff_hz)
                synth.set_param(ParamId.RESONANCE_Q, 1.0)
                synth.set_param(ParamId.FILTER_ENV_AMT, 0.0)
                synth.set_param(ParamId.LFO_DEPTH, 0.0)
                synth.set_param(ParamId.DRIVE, 1.0)
                synth.set_param(ParamId.DELAY_MIX, 0.0)
                synth.set_param(ParamId.ATTACK_SEC, 0.005)
                synth.set_param(ParamId.SUSTAIN_LEVEL, 1.0)
                synth.set_param(ParamId.MASTER_GAIN, 0.45)
                synth.reset()

                evts = [
                    make_scheduled_event(0, DSPLAB_EVT_NOTE_ON_CH, channel=1, int_arg=48, f0=0.85),
                    make_scheduled_event(0, DSPLAB_EVT_NOTE_ON_CH, channel=2, int_arg=55, f0=0.80),
                    make_scheduled_event(0, DSPLAB_EVT_NOTE_ON_CH, channel=3, int_arg=64, f0=0.80),
                ]
                out_l, out_r = synth_render_events(synth, evts, frames)
                _check_finite_and_stats(out_l, out_r)
                m = measure_aural_buffers(
                    out_l, out_r, sr, start_frame=2400, end_frame=frames, backend=backend
                )
                assert m["evidence_kind"] == "measurement"
                measured_pair.append(float(m["spectral_centroid_hz"]))

        c_low, c_high = measured_pair
        assert c_high > c_low * 1.8, (
            f"Gate E3 expected norm cutoff 0.75 ({cutoff_high:.1f} Hz) to raise spectral_centroid_hz "
            f"over norm 0.25 ({cutoff_low:.1f} Hz) on {backend}, got {c_low:.1f} -> {c_high:.1f} Hz"
        )
        centroids[backend] = (c_low, c_high)

    return {
        "max_roundtrip_err": max_roundtrip_err,
        "max_parity_err": max_parity_err,
        "max_readback_err": max_readback_err,
        "centroids": centroids,
    }


def test_gate_e4_sample_accurate_automation_curves() -> dict[str, float]:
    """Gate E4: Dense DSPLAB_EVT_PARAM_SET automation curve parity & exact sub-block frame_offset."""
    sr = 48_000.0
    total_frames = 24_000  # 0.5 s
    lib_rust, _ = load_wave6_lib("rust")

    events: list[DspLabScheduledEvent] = [
        make_scheduled_event(37, DSPLAB_EVT_NOTE_ON_CH, channel=1, int_arg=48, f0=0.85),
        make_scheduled_event(91, DSPLAB_EVT_NOTE_ON_CH, channel=2, int_arg=55, f0=0.80),
        make_scheduled_event(163, DSPLAB_EVT_NOTE_ON_CH, channel=3, int_arg=59, f0=0.78),
        make_scheduled_event(229, DSPLAB_EVT_NOTE_ON_CH, channel=4, int_arg=64, f0=0.75),
    ]

    # Dense sample-accurate cutoff & drive ramp every 24 frames (1000 sub-block events!)
    step_frames = 24
    num_steps = total_frames // step_frames
    for idx in range(num_steps):
        frame = idx * step_frames
        norm_c = 0.18 + 0.68 * (idx / max(1, num_steps - 1))
        cutoff_hz = param_norm_to_phys(ParamId.CUTOFF_HZ, norm_c, lib=lib_rust)
        events.append(
            make_scheduled_event(
                frame, DSPLAB_EVT_PARAM_SET, int_arg=int(ParamId.CUTOFF_HZ), f0=cutoff_hz
            )
        )
        if idx % 4 == 0:
            drive_val = 1.2 + 2.2 * (idx / max(1, num_steps - 1))
            events.append(
                make_scheduled_event(
                    frame, DSPLAB_EVT_PARAM_SET, int_arg=int(ParamId.DRIVE), f0=drive_val
                )
            )

    for ch, note in ((1, 48), (2, 55), (3, 59), (4, 64)):
        events.append(make_scheduled_event(19_213, DSPLAB_EVT_NOTE_OFF_CH, channel=ch, int_arg=note))
    events.sort(key=lambda e: int(e.frame_offset))

    rendered: dict[str, tuple[Any, Any]] = {}
    for backend in ("rust", "cpp"):
        with PolySynthEngine(sample_rate=sr, backend=backend) as synth:
            synth.set_param(ParamId.WAVEFORM, 1.0)
            synth.set_param(ParamId.RESONANCE_Q, 2.1)
            synth.set_param(ParamId.DELAY_MIX, 0.15)
            synth.set_param(ParamId.MASTER_GAIN, 0.40)
            synth.reset()
            init_snap = synth_export_snapshot(synth)

            out_l, out_r = synth_render_events(synth, events, total_frames)
            peak, rms = _check_finite_and_stats(out_l, out_r)
            assert rms > 0.01 and peak < 2.5

            # Restore initial snapshot + reset() to prove bit-exact determinism (0.0 jitter)
            synth_import_snapshot(synth, init_snap)
            synth.reset()
            rep_l, rep_r = synth_render_events(synth, events, total_frames)
            rep_diff = max(
                max(abs(a - b) for a, b in zip(out_l, rep_l)),
                max(abs(a - b) for a, b in zip(out_r, rep_r)),
            )
            assert rep_diff == 0.0, f"Gate E4 repeat render jitter on {backend}: {rep_diff}"
            rendered[backend] = (out_l, out_r)

    max_parity_diff = max(
        max(abs(a - b) for a, b in zip(rendered["rust"][0], rendered["cpp"][0])),
        max(abs(a - b) for a, b in zip(rendered["rust"][1], rendered["cpp"][1])),
    )
    assert max_parity_diff < 1e-4, (
        f"Gate E4 C++ vs Rust sample-accurate automation parity diverged: {max_parity_diff:.3e}"
    )

    # Exact sub-block frame_offset shift invariance: offset 137 vs offset 251 (shift = 114 samples)
    max_shift_err = 0.0
    offset_a = 137
    offset_b = 251
    span = 4096
    for backend in ("rust", "cpp"):
        with PolySynthEngine(sample_rate=sr, backend=backend) as synth:
            synth.set_param(ParamId.WAVEFORM, 1.0)
            synth.set_param(ParamId.LFO_DEPTH, 0.0)  # disable free-running LFO for shift invariance
            synth.set_param(ParamId.DELAY_MIX, 0.0)
            synth.set_param(ParamId.ATTACK_SEC, 0.001)
            synth.reset()
            la, ra = synth_render_events(
                synth,
                [make_scheduled_event(offset_a, DSPLAB_EVT_NOTE_ON_CH, channel=1, int_arg=60, f0=0.9)],
                offset_b + span,
            )

            synth.reset()
            lb, rb = synth_render_events(
                synth,
                [make_scheduled_event(offset_b, DSPLAB_EVT_NOTE_ON_CH, channel=1, int_arg=60, f0=0.9)],
                offset_b + span,
            )

            assert max(abs(x) for x in la[:offset_a]) == 0.0
            assert max(abs(x) for x in lb[:offset_b]) == 0.0
            assert max(abs(x) for x in la[offset_a : offset_a + 16]) > 1e-4
            assert max(abs(x) for x in lb[offset_b : offset_b + 16]) > 1e-4

            for i in range(span):
                err = max(
                    abs(la[offset_a + i] - lb[offset_b + i]),
                    abs(ra[offset_a + i] - rb[offset_b + i]),
                )
                max_shift_err = max(max_shift_err, err)
            assert max_shift_err < 1e-7, (
                f"Gate E4 sub-block frame_offset shift drifted on {backend}: {max_shift_err:.3e}"
            )

    return {
        "max_parity_diff": max_parity_diff,
        "max_shift_err": max_shift_err,
    }


def test_gate_e5_mpe_channel_isolation_sustain_and_seek_flush() -> dict[str, Any]:
    """Gate E5: Same note 60 on MPE ch 2 (+12 st) & ch 3 (-12 st), CC64 sustain, and SeekFlush."""
    sr = 48_000.0
    total_frames = 36_000  # 0.75 s
    freq_c5 = 440.0 * (2.0 ** ((72 - 69) / 12.0))  # 523.251 Hz (+12 st from note 60)
    freq_c4 = 440.0 * (2.0 ** ((60 - 69) / 12.0))  # 261.626 Hz (unbent note 60)
    freq_c3 = 440.0 * (2.0 ** ((48 - 69) / 12.0))  # 130.813 Hz (-12 st from note 60)

    mpe_events = [
        make_scheduled_event(0, DSPLAB_EVT_SUSTAIN, int_arg=1),
        make_scheduled_event(0, DSPLAB_EVT_NOTE_ON_CH, channel=2, int_arg=60, f0=0.85),
        make_scheduled_event(0, DSPLAB_EVT_NOTE_ON_CH, channel=3, int_arg=60, f0=0.85),
        make_scheduled_event(0, DSPLAB_EVT_CH_EXPR, channel=2, f0=+0.25, f1=0.25, f2=0.40),
        make_scheduled_event(0, DSPLAB_EVT_CH_EXPR, channel=3, f0=-0.25, f1=-0.20, f2=0.20),
        # Release ch 2 note 60 at 0.25 s while CC64 sustain is held
        make_scheduled_event(12_000, DSPLAB_EVT_NOTE_OFF_CH, channel=2, int_arg=60),
        # Loop-boundary SeekFlush at 0.50 s (~3 ms click-free fade-out + tail clear)
        make_scheduled_event(24_000, DSPLAB_EVT_SEEK_FLUSH),
    ]

    rendered: dict[str, tuple[Any, Any]] = {}
    metrics: dict[str, dict[str, float]] = {}

    for backend in ("rust", "cpp"):
        with PolySynthEngine(sample_rate=sr, backend=backend) as synth:
            synth.set_param(ParamId.WAVEFORM, 0.0)  # Pure Sine for exact pitch-bend spectral proof
            synth.set_param(ParamId.CUTOFF_HZ, 16_000.0)
            synth.set_param(ParamId.RESONANCE_Q, 0.707)
            synth.set_param(ParamId.FILTER_ENV_AMT, 0.0)
            synth.set_param(ParamId.LFO_DEPTH, 0.0)
            synth.set_param(ParamId.DRIVE, 1.0)
            synth.set_param(ParamId.DELAY_MIX, 0.0)
            synth.set_param(ParamId.ATTACK_SEC, 0.002)
            synth.set_param(ParamId.DECAY_SEC, 0.02)
            synth.set_param(ParamId.SUSTAIN_LEVEL, 1.0)
            synth.set_param(ParamId.RELEASE_SEC, 0.30)
            synth.set_param(ParamId.MASTER_GAIN, 0.45)
            synth.set_param(ParamId.PITCH_BEND_RANGE_SEMIS, 48.0)
            synth.reset()

            out_l, out_r = synth_render_events(synth, mpe_events, total_frames)
            _check_finite_and_stats(out_l, out_r)
            rendered[backend] = (out_l, out_r)

            # 1. Active MPE window [2000, 11000): both +12 st (C5) & -12 st (C3) present;
            #    only tiny (< -25 dB) cubic tanh saturator IMD at f_C5 - 2*f_C3 = C4, no unbent voice.
            active_slice = out_l[2000:11_000]
            amp_c5 = _dft_tone_amplitude(active_slice, sr, freq_c5)
            amp_c3 = _dft_tone_amplitude(active_slice, sr, freq_c3)
            amp_c4 = _dft_tone_amplitude(active_slice, sr, freq_c4)
            assert amp_c5 > 0.05 and amp_c3 > 0.05, (
                f"Gate E5 expected simultaneous +12 st & -12 st tones on {backend}, "
                f"got C5={amp_c5:.4f}, C3={amp_c3:.4f}"
            )
            assert amp_c4 < 0.06 * min(amp_c5, amp_c3), (
                f"Gate E5 unexpected unbent C4 leakage on {backend}: {amp_c4:.4f}"
            )

            # 2. CC64 sustain hold window [13000, 22000): ch 2 (+12 st) remains held by CC64!
            sustained_slice = out_l[13_000:22_000]
            sust_c5 = _dft_tone_amplitude(sustained_slice, sr, freq_c5)
            sust_c3 = _dft_tone_amplitude(sustained_slice, sr, freq_c3)
            assert sust_c5 > 0.85 * amp_c5 and sust_c3 > 0.85 * amp_c3, (
                f"Gate E5 CC64 sustain failed to hold released MPE ch 2 note 60 on {backend}: "
                f"before={amp_c5:.4f}, sustained={sust_c5:.4f}"
            )

            # 3. SeekFlush @ frame 24_000: smooth ~3 ms fade without click spike, then total silence
            max_flush_step = 0.0
            for idx in range(23_950, 24_300):
                step = max(
                    abs(out_l[idx] - out_l[idx - 1]),
                    abs(out_r[idx] - out_r[idx - 1]),
                )
                max_flush_step = max(max_flush_step, step)
            assert max_flush_step < 0.12, (
                f"Gate E5 click discontinuity detected across SeekFlush boundary on {backend}: "
                f"max_step={max_flush_step:.4f}"
            )

            post_flush_peak = max(
                max(abs(x) for x in out_l[24_400:]),
                max(abs(x) for x in out_r[24_400:]),
            )
            assert post_flush_peak < 1e-6, (
                f"Gate E5 expected silence after ~3 ms SeekFlush ramp on {backend}, "
                f"got peak={post_flush_peak:.3e}"
            )

            # 4. Also verify channel-scoped note_off_ch WITHOUT sustain releases ch 2 while ch 3 rings
            synth.reset()
            synth.set_param(ParamId.RELEASE_SEC, 0.01)
            synth.reset()
            no_sust_evts = [
                make_scheduled_event(0, DSPLAB_EVT_NOTE_ON_CH, channel=2, int_arg=60, f0=0.85),
                make_scheduled_event(0, DSPLAB_EVT_NOTE_ON_CH, channel=3, int_arg=60, f0=0.85),
                make_scheduled_event(0, DSPLAB_EVT_CH_EXPR, channel=2, f0=+0.25),
                make_scheduled_event(0, DSPLAB_EVT_CH_EXPR, channel=3, f0=-0.25),
                make_scheduled_event(4_000, DSPLAB_EVT_NOTE_OFF_CH, channel=2, int_arg=60),
            ]
            ns_l, _ = synth_render_events(synth, no_sust_evts, 14_000)
            tail_c5 = _dft_tone_amplitude(ns_l[7_000:13_500], sr, freq_c5)
            tail_c3 = _dft_tone_amplitude(ns_l[7_000:13_500], sr, freq_c3)
            assert tail_c5 < 1e-3 and tail_c3 > 0.05, (
                f"Gate E5 note_off_ch(ch=2, 60) failed to isolate ch 3 note 60 on {backend}: "
                f"C5={tail_c5:.4e}, C3={tail_c3:.4f}"
            )

            metrics[backend] = {
                "amp_c5": amp_c5,
                "amp_c3": amp_c3,
                "max_flush_step": max_flush_step,
                "post_flush_peak": post_flush_peak,
            }

    max_parity_diff = max(
        max(abs(a - b) for a, b in zip(rendered["rust"][0], rendered["cpp"][0])),
        max(abs(a - b) for a, b in zip(rendered["rust"][1], rendered["cpp"][1])),
    )
    assert max_parity_diff < 1e-4, (
        f"Gate E5 C++ vs Rust MPE/Sustain/SeekFlush parity diverged: {max_parity_diff:.3e}"
    )

    return {
        "max_parity_diff": max_parity_diff,
        "metrics": metrics,
    }


def test_gate_e6_preset_snapshot_and_json_roundtrip() -> dict[str, Any]:
    """Gate E6: Lossless DspLabPresetSnapshot & dsplab.preset/v1 JSON round-trip (incl. C++ -> Rust)."""
    sr = 48_000.0
    frames = 16_000
    patch_values: dict[ParamId, float] = {
        ParamId.WAVEFORM: 2.0,  # Square
        ParamId.CUTOFF_HZ: 1425.0,
        ParamId.RESONANCE_Q: 2.75,
        ParamId.ATTACK_SEC: 0.015,
        ParamId.DECAY_SEC: 0.24,
        ParamId.SUSTAIN_LEVEL: 0.72,
        ParamId.RELEASE_SEC: 0.45,
        ParamId.DELAY_TIME_SEC: 0.22,
        ParamId.DELAY_FEEDBACK: 0.38,
        ParamId.DELAY_MIX: 0.28,
        ParamId.MASTER_GAIN: 0.38,
        ParamId.FILTER_ENV_AMT: 0.32,
        ParamId.LFO_RATE_HZ: 2.4,
        ParamId.LFO_DEPTH: 0.12,
        ParamId.DRIVE: 2.1,
        ParamId.FILTER_TYPE: 0.0,  # TPT SVF 12 dB (sample-exact across C++ and Rust)
        ParamId.UNISON_VOICES: 3.0,
        ParamId.UNISON_DETUNE_CENTS: 14.5,
        ParamId.PITCH_BEND_RANGE_SEMIS: 24.0,
    }

    test_events = [
        make_scheduled_event(0, DSPLAB_EVT_NOTE_ON_CH, channel=2, int_arg=57, f0=0.82),
        make_scheduled_event(0, DSPLAB_EVT_NOTE_ON_CH, channel=3, int_arg=64, f0=0.78),
        make_scheduled_event(0, DSPLAB_EVT_CH_EXPR, channel=2, f0=0.125, f1=0.15, f2=0.3),
        make_scheduled_event(11_000, DSPLAB_EVT_NOTE_OFF_CH, channel=2, int_arg=57),
        make_scheduled_event(11_000, DSPLAB_EVT_NOTE_OFF_CH, channel=3, int_arg=64),
    ]

    snapshots: dict[str, DspLabPresetSnapshot] = {}
    orig_renders: dict[str, tuple[Any, Any]] = {}
    same_backend_max_diff = 0.0
    json_roundtrip_max_diff = 0.0

    for backend in ("rust", "cpp"):
        with PolySynthEngine(sample_rate=sr, backend=backend) as src_eng:
            for pid, val in patch_values.items():
                src_eng.set_param(pid, val)
            src_eng.reset()

            snap = synth_export_snapshot(src_eng)
            snapshots[backend] = snap
            orig_l, orig_r = synth_render_events(src_eng, test_events, frames)
            _, rms = _check_finite_and_stats(orig_l, orig_r)
            assert rms > 0.01
            orig_renders[backend] = (orig_l, orig_r)

        # 1. Same-backend binary snapshot import -> bit-identical audio
        with PolySynthEngine(sample_rate=sr, backend=backend) as dst_eng:
            synth_import_snapshot(dst_eng, snapshots[backend])
            imp_l, imp_r = synth_render_events(dst_eng, test_events, frames)
            diff = max(
                max(abs(a - b) for a, b in zip(orig_renders[backend][0], imp_l)),
                max(abs(a - b) for a, b in zip(orig_renders[backend][1], imp_r)),
            )
            same_backend_max_diff = max(same_backend_max_diff, diff)
            assert diff < 1e-7, (
                f"Gate E6 same-backend snapshot round-trip diverged on {backend}: {diff:.3e}"
            )

        # 2. Relocatable dsplab.preset/v1 JSON serialization -> reload -> sample-exact audio
        preset_obj = snapshot_to_preset_dict(snapshots[backend], name="Gate E6 Qualification Patch")
        json_text = json.dumps(preset_obj, indent=2, sort_keys=True)
        reloaded_obj = json.loads(json_text)
        reloaded_snap = preset_dict_to_snapshot(reloaded_obj)

        with PolySynthEngine(sample_rate=sr, backend=backend) as json_eng:
            synth_import_snapshot(json_eng, reloaded_snap)
            jl, jr = synth_render_events(json_eng, test_events, frames)
            jdiff = max(
                max(abs(a - b) for a, b in zip(orig_renders[backend][0], jl)),
                max(abs(a - b) for a, b in zip(orig_renders[backend][1], jr)),
            )
            json_roundtrip_max_diff = max(json_roundtrip_max_diff, jdiff)
            assert jdiff < 1e-6, (
                f"Gate E6 JSON dsplab.preset/v1 round-trip diverged on {backend}: {jdiff:.3e}"
            )

    # 3. Cross-backend C++ snapshot -> fresh Rust engine (and Rust snapshot -> fresh C++ engine)
    for pid in range(19):
        assert abs(snapshots["cpp"].values[pid] - snapshots["rust"].values[pid]) < 1e-6

    with PolySynthEngine(sample_rate=sr, backend="rust") as rust_from_cpp:
        synth_import_snapshot(rust_from_cpp, snapshots["cpp"])
        rc_l, rc_r = synth_render_events(rust_from_cpp, test_events, frames)

    cross_diff = max(
        max(abs(a - b) for a, b in zip(orig_renders["cpp"][0], rc_l)),
        max(abs(a - b) for a, b in zip(orig_renders["cpp"][1], rc_r)),
    )
    assert cross_diff < 1e-4, (
        f"Gate E6 C++ -> Rust cross-backend snapshot render diverged: {cross_diff:.3e}"
    )

    # 4. Verify all factory presets/*.json load and round-trip cleanly across both backends
    preset_files = sorted(PRESETS_DIR.glob("*.json"))
    for p_path in preset_files:
        for backend in ("rust", "cpp"):
            with PolySynthEngine(sample_rate=sr, backend=backend) as p_eng:
                load_preset(p_eng, p_path)
                p_eng.reset()
                psnap = synth_export_snapshot(p_eng)
                pl1, pr1 = synth_render_events(p_eng, test_events[:2], 2048)
                _check_finite_and_stats(pl1, pr1)

            with PolySynthEngine(sample_rate=sr, backend=backend) as p_eng2:
                synth_import_snapshot(p_eng2, psnap)
                pl2, pr2 = synth_render_events(p_eng2, test_events[:2], 2048)
                pdiff = max(
                    max(abs(a - b) for a, b in zip(pl1, pl2)),
                    max(abs(a - b) for a, b in zip(pr1, pr2)),
                )
                assert pdiff < 1e-7, f"Factory preset {p_path.name} snapshot mismatch on {backend}"

    return {
        "same_backend_max_diff": same_backend_max_diff,
        "json_roundtrip_max_diff": json_roundtrip_max_diff,
        "cpp_to_rust_diff": cross_diff,
        "factory_presets_verified": len(preset_files),
    }


def test_gate_e7_dynamic_fx_topology_pdc_and_fdn_tail() -> dict[str, Any]:
    """Gate E7: Dynamic bypass mask, PDC latency_samples 72 -> 0 impulse alignment, FDN tail < -60 dBFS."""
    sr = 48_000.0
    impulse_len = 256
    impulse = [0.50] + [0.0] * (impulse_len - 1)

    tail_final_db: dict[str, float] = {}
    pdc_renders_for_parity: dict[str, tuple[Any, Any]] = {}

    for backend in ("rust", "cpp"):
        with StereoFxEngine(sample_rate=sr, max_block_size=256, backend=backend) as fx:
            assert fx_get_bypass_mask(fx) == 0
            lat_active = fx.latency_samples
            tail_active = fx.tail_samples
            assert lat_active == 72, (
                f"Gate E7 expected lookahead limiter latency_samples == 72 @ 48 kHz on {backend}, "
                f"got {lat_active}"
            )
            assert tail_active > 0

            # Isolate lookahead limiter stage (bit 2 = 0 active; chorus, phaser, reverb bypassed)
            fx_set_bypass_mask(
                fx,
                int(FxBypassBit.CHORUS | FxBypassBit.PHASER | FxBypassBit.FDN_REVERB),
            )
            assert fx.latency_samples == 72
            fx.set_param(FxParamId.COMP_THRESH_DB, 0.0)
            fx.set_param(FxParamId.COMP_RATIO, 1.0)
            fx.set_param(FxParamId.LIMITER_CEILING_DB, 0.0)
            fx.reset()

            pdc_l, pdc_r = fx.process(impulse, impulse)
            _check_finite_and_stats(pdc_l, pdc_r)
            pdc_renders_for_parity[backend] = (pdc_l, pdc_r)
            peak_idx_72 = max(range(impulse_len), key=lambda i: abs(pdc_l[i]))
            assert peak_idx_72 == 72, (
                f"Gate E7 expected impulse peak at exact PDC frame 72 on {backend}, got frame {peak_idx_72}"
            )
            assert max(abs(x) for x in pdc_l[:72]) < 1e-7
            assert abs(pdc_l[72] - 0.50) < 1e-2 and abs(pdc_r[72] - 0.50) < 1e-2

            # Toggle bit 2 (COMP_LIMITER bypass): latency_samples switches 72 -> 0, peak lands at frame 0!
            byp_all = int(
                FxBypassBit.CHORUS
                | FxBypassBit.PHASER
                | FxBypassBit.COMP_LIMITER
                | FxBypassBit.FDN_REVERB
            )
            fx_set_bypass_mask(fx, byp_all)
            assert fx_get_bypass_mask(fx) == byp_all
            assert fx.latency_samples == 0, (
                f"Gate E7 expected latency_samples == 0 when limiter bypassed on {backend}, "
                f"got {fx.latency_samples}"
            )
            fx.reset()

            byp_l, byp_r = fx.process(impulse, impulse)
            _check_finite_and_stats(byp_l, byp_r)
            peak_idx_0 = max(range(impulse_len), key=lambda i: abs(byp_l[i]))
            assert peak_idx_0 == 0, (
                f"Gate E7 expected impulse peak at exact frame 0 when limiter bypassed on {backend}, "
                f"got frame {peak_idx_0}"
            )
            assert abs(byp_l[0] - 0.50) < 1e-6 and abs(byp_r[0] - 0.50) < 1e-6
            assert max(abs(x) for x in byp_l[1:]) < 1e-7

            # Also verify bit 2 alone drops latency 72 -> 0 and bit 3 drops FDN tail_samples
            fx_set_bypass_mask(fx, int(FxBypassBit.COMP_LIMITER))
            assert fx.latency_samples == 0
            tail_with_rev = fx.tail_samples
            fx_set_bypass_mask(fx, int(FxBypassBit.COMP_LIMITER | FxBypassBit.FDN_REVERB))
            tail_no_rev = fx.tail_samples
            assert tail_no_rev < tail_with_rev <= tail_active, (
                f"Gate E7 expected bypassing FDN reverb to reduce tail_samples on {backend}: "
                f"with_rev={tail_with_rev}, bypassed={tail_no_rev}"
            )

            # Re-enable 8x8 FDN Reverb and verify tail decays cleanly below -60 dBFS
            fx_set_bypass_mask(
                fx,
                int(FxBypassBit.CHORUS | FxBypassBit.PHASER | FxBypassBit.COMP_LIMITER),
            )
            fx.set_param(FxParamId.REVERB_MIX, 0.50)
            fx.set_param(FxParamId.REVERB_DECAY, 0.50)
            fx.set_param(FxParamId.REVERB_DAMPING, 0.35)
            fx.reset()

            burst_len = 2400
            burst_l = [0.70 * math.sin(2.0 * math.pi * 330.0 * i / sr) for i in range(burst_len)]
            burst_r = [0.70 * math.sin(2.0 * math.pi * 440.0 * i / sr) for i in range(burst_len)]
            wet_l, wet_r = fx.process(burst_l, burst_r)
            _check_finite_and_stats(wet_l, wet_r)

            early_zeros = [0.0] * 4096
            early_l, early_r = fx.process(early_zeros, early_zeros)
            _, early_rms = _check_finite_and_stats(early_l, early_r)
            assert early_rms > 1e-4, (
                f"Gate E7 expected audible early FDN reverb tail on {backend}, got rms={early_rms:.3e}"
            )

            # Drain across declared tail_samples + margin and verify decay below -60 dBFS
            drain_frames = max(int(fx.tail_samples) + 24_000, 144_000)
            zeros_drain = [0.0] * drain_frames
            fx.process(zeros_drain, zeros_drain)

            final_zeros = [0.0] * 4096
            fin_l, fin_r = fx.process(final_zeros, final_zeros)
            fin_peak, fin_rms = _check_finite_and_stats(fin_l, fin_r)
            fin_db = 20.0 * math.log10(max(1e-12, fin_peak))
            assert fin_db < -60.0, (
                f"Gate E7 expected FDN reverb tail peak < -60 dBFS after tail drain on {backend}, "
                f"got {fin_db:.2f} dBFS (peak={fin_peak:.3e}, rms={fin_rms:.3e})"
            )
            tail_final_db[backend] = fin_db

    pdc_parity = max(
        max(abs(a - b) for a, b in zip(pdc_renders_for_parity["rust"][0], pdc_renders_for_parity["cpp"][0])),
        max(abs(a - b) for a, b in zip(pdc_renders_for_parity["rust"][1], pdc_renders_for_parity["cpp"][1])),
    )
    assert pdc_parity < 1e-4, f"Gate E7 C++ vs Rust PDC impulse parity diverged: {pdc_parity:.3e}"

    return {
        "tail_final_db": tail_final_db,
        "fx_parity": pdc_parity,
    }


def test_dsplab_reference_multitimbral_compare() -> dict[str, Any]:
    """dsplab_reference/v1: capabilities wave6_ready, zero-drift qn_to_frame, multi-timbral compare."""
    caps = capabilities_list()
    assert caps["schema"] == "dsplab.capabilities/v1"
    ref_prof = caps["profiles"][PROFILE_REFERENCE]
    assert ref_prof["available"] is True
    assert ref_prof["wave6_ready"] is True
    assert set(ref_prof["backends"]) == {"rust", "cpp"}
    for b_name in ("rust", "cpp"):
        assert caps["backends"][b_name]["wave6_ready"] is True
        assert caps["backends"][b_name]["missing_wave6_symbols"] == []

    # 1. Exact rational qn_to_frame across piecewise step-tempo map & 10,000-step zero-drift check
    piecewise_tempo = [
        (Fraction(0, 1), 120.0),
        (Fraction(4, 1), 96.0),
        (Fraction(8, 1), 160.0),
    ]
    assert qn_to_frame(0, piecewise_tempo, 48_000) == 0
    assert qn_to_frame(Fraction(4, 1), piecewise_tempo, 48_000) == 96_000
    assert qn_to_frame(Fraction(8, 1), piecewise_tempo, 48_000) == 216_000
    assert qn_to_frame(Fraction(11, 1), piecewise_tempo, 48_000) == 270_000

    # 10,000 rational triplets (1/3 beat each) at 137 BPM -> exact analytical integral, 0 drift
    huge_qn = sum((Fraction(1, 3) for _ in range(10_000)), Fraction(0, 1))
    expected_huge_frame = int(round(huge_qn * Fraction(60, 137) * 48_000))
    assert qn_to_frame(huge_qn, [(0, 137.0)], 48_000) == expected_huge_frame

    # 2. Multi-timbral voicing comparison: no_addition vs rootless_voicing + sample-zone hi-hat pulse
    sr = 48_000
    closed_hat = [
        0.08 * math.exp(-i / 220.0) * math.sin(2.0 * math.pi * 6200.0 * i / sr)
        for i in range(1200)
    ]
    open_hat = [
        0.09 * math.exp(-i / 1800.0) * math.sin(2.0 * math.pi * 5400.0 * i / sr)
        for i in range(6000)
    ]
    pad_zones = [
        {
            "midi_key": 42,
            "pcm_l": closed_hat,
            "pcm_r": closed_hat,
            "start_frame": 0,
            "end_frame": len(closed_hat),
            "one_shot": True,
            "choke_group": 1,
            "velocity_sensitivity": 0.0,
            "fade_in_frames": 0,
            "fade_out_frames": 0,
        },
        {
            "midi_key": 46,
            "pcm_l": open_hat,
            "pcm_r": open_hat,
            "start_frame": 0,
            "end_frame": len(open_hat),
            "one_shot": True,
            "choke_group": 1,
            "velocity_sensitivity": 0.0,
            "fade_in_frames": 0,
            "fade_out_frames": 0,
        },
    ]
    pad_triggers = [
        {"midi_key": 42, "start_qn": Fraction(0, 2), "velocity": 0.9},
        {"midi_key": 46, "start_qn": Fraction(1, 2), "velocity": 0.9},
        {"midi_key": 42, "start_qn": Fraction(2, 2), "velocity": 0.9},  # chokes open hat!
        {"midi_key": 42, "start_qn": Fraction(3, 2), "velocity": 0.9},
        {"midi_key": 42, "start_qn": Fraction(4, 2), "velocity": 0.9},
        {"midi_key": 46, "start_qn": Fraction(5, 2), "velocity": 0.9},
        {"midi_key": 42, "start_qn": Fraction(6, 2), "velocity": 0.9},
        {"midi_key": 42, "start_qn": Fraction(7, 2), "velocity": 0.9},
    ]

    candidates = {
        "no_addition": [
            {
                "note": 36,
                "start_qn": Fraction(0, 1),
                "duration_qn": Fraction(4, 1),
                "velocity": 0.72,
                "channel": 1,
            },
        ],
        "rootless_voicing": [
            {
                "note": 36,
                "start_qn": Fraction(0, 1),
                "duration_qn": Fraction(4, 1),
                "velocity": 0.72,
                "channel": 1,
            },
            {"kind": "sustain", "qn": Fraction(0, 1), "down": True},
            # Rootless Cmaj9 (E4, G4, B4, D5) entering on beat 1/2 with MPE micro-expression
            {
                "note": 64,
                "start_qn": Fraction(1, 2),
                "duration_qn": Fraction(3, 1),
                "velocity": 0.82,
                "channel": 2,
                "timbre": 0.15,
            },
            {
                "note": 67,
                "start_qn": Fraction(1, 2),
                "duration_qn": Fraction(3, 1),
                "velocity": 0.80,
                "channel": 3,
                "timbre": 0.10,
            },
            {
                "note": 71,
                "start_qn": Fraction(1, 2),
                "duration_qn": Fraction(3, 1),
                "velocity": 0.80,
                "channel": 4,
                "pitch_bend_norm": 0.002,
            },
            {
                "note": 74,
                "start_qn": Fraction(1, 2),
                "duration_qn": Fraction(3, 1),
                "velocity": 0.84,
                "channel": 5,
                "pressure": 0.25,
            },
            {"kind": "sustain", "qn": Fraction(15, 4), "down": False},
        ],
    }

    epiano_preset = PRESETS_DIR / "voicing_epiano.json"
    warm_pad_preset = PRESETS_DIR / "warm_pad.json"
    chosen_preset = (
        epiano_preset
        if epiano_preset.is_file()
        else (warm_pad_preset if warm_pad_preset.is_file() else None)
    )

    lufs_by_backend: dict[str, tuple[float, float]] = {}
    total_frames_expected = 96_000 + 24_000  # 4 beats @ 120 BPM (2.0 s) + 0.5 s tail @ 48 kHz

    with tempfile.TemporaryDirectory() as tmp:
        tmp_root = Path(tmp)
        for backend in ("rust", "cpp"):
            out_dir = tmp_root / f"compare_{backend}"
            manifest = midi_reference_compare_wavs(
                out_dir,
                candidates,
                tempo_map=[(0, 120.0)],
                body_beats=4.0,
                tail_sec=0.5,
                sample_rate=sr,
                preset_path=chosen_preset,
                pad_zones=pad_zones,
                pad_triggers=pad_triggers,
                backend=backend,
            )

            assert manifest["schema"] == SCHEMA_MIDI_REFERENCE_COMPARE
            assert manifest["profile"] == PROFILE_REFERENCE
            assert manifest["backend"] == backend
            assert manifest["frame_locked"] is True
            assert manifest["sample_rate"] == sr
            assert manifest["body_frames"] == 96_000
            assert manifest["tail_frames"] == 24_000
            assert manifest["total_frames"] == total_frames_expected
            assert manifest["human_listening"] == "not_performed"

            rec_base = manifest["candidates"]["no_addition"]
            rec_voicing = manifest["candidates"]["rootless_voicing"]
            for rec in (rec_base, rec_voicing):
                assert rec["schema"] == SCHEMA_MIDI_REFERENCE_RENDER
                assert rec["profile"] == PROFILE_REFERENCE
                assert rec["backend"] == backend
                assert rec["sample_rate"] == sr
                assert rec["body_frames"] == 96_000
                assert rec["tail_frames"] == 24_000
                assert rec["total_frames"] == total_frames_expected
                assert rec["pad_zone_count"] == 2
                assert rec["pad_trigger_count"] == 8
                assert rec["human_listening"] == "not_performed"
                assert rec["measurement"]["evidence_kind"] == "measurement"
                assert len(rec["output_sha256"]) == 64

                wav_l, wav_r, wav_sr = _read_wav_stereo_f32(Path(rec["output_path"]))
                assert wav_sr == sr and len(wav_l) == total_frames_expected
                _check_finite_and_stats(wav_l, wav_r)

            assert rec_base["output_sha256"] != rec_voicing["output_sha256"]
            base_lufs = float(rec_base["measurement"]["integrated_lufs"])
            voicing_lufs = float(rec_voicing["measurement"]["integrated_lufs"])
            assert voicing_lufs > base_lufs + 1.0, (
                f"Expected rootless_voicing to carry higher integrated loudness than no_addition "
                f"on {backend}: base={base_lufs:.2f}, voicing={voicing_lufs:.2f} LUFS"
            )
            lufs_by_backend[backend] = (base_lufs, voicing_lufs)

            # Non-overwrite enforcement: existing candidate WAV refuses overwrite without mutation
            base_wav_path = Path(rec_base["output_path"])
            before_bytes = base_wav_path.read_bytes()
            raised_compare = False
            try:
                midi_reference_compare_wavs(
                    out_dir,
                    candidates,
                    body_beats=4.0,
                    tail_sec=0.5,
                    sample_rate=sr,
                    backend=backend,
                )
            except FileExistsError:
                raised_compare = True
            assert raised_compare, f"Expected FileExistsError on duplicate compare dir ({backend})"
            assert base_wav_path.read_bytes() == before_bytes

            raised_single = False
            try:
                midi_reference_render_wav(
                    base_wav_path,
                    candidates["no_addition"],
                    body_beats=4.0,
                    tail_sec=0.5,
                    sample_rate=sr,
                    backend=backend,
                )
            except FileExistsError:
                raised_single = True
            assert raised_single, f"Expected FileExistsError on existing output_path ({backend})"
            assert base_wav_path.read_bytes() == before_bytes

    return {
        "total_frames": total_frames_expected,
        "lufs_by_backend": lufs_by_backend,
    }


def main() -> None:
    e3 = test_gate_e3_parameter_descriptors_and_aural_readback()
    e4 = test_gate_e4_sample_accurate_automation_curves()
    e5 = test_gate_e5_mpe_channel_isolation_sustain_and_seek_flush()
    e6 = test_gate_e6_preset_snapshot_and_json_roundtrip()
    e7 = test_gate_e7_dynamic_fx_topology_pdc_and_fdn_tail()
    ref = test_dsplab_reference_multitimbral_compare()

    print("[PASS] Wave 6 Glass-Box Qualification Suite (Gates E3-E7 + dsplab_reference/v1) passed.")
    print(
        f"       (E3) All 19 params round-trip={e3['max_roundtrip_err']:.2e}, "
        f"C++/Rust parity={e3['max_parity_err']:.2e}, "
        f"AURAL centroid (rust={e3['centroids']['rust'][0]:.0f}->{e3['centroids']['rust'][1]:.0f} Hz, "
        f"cpp={e3['centroids']['cpp'][0]:.0f}->{e3['centroids']['cpp'][1]:.0f} Hz)"
    )
    print(
        f"       (E4) Sample-accurate 1000-pt automation C++/Rust diff={e4['max_parity_diff']:.2e}, "
        f"sub-block shift err={e4['max_shift_err']:.2e}"
    )
    print(
        f"       (E5) MPE ch 2 (+12 st) & ch 3 (-12 st) note 60 isolation + CC64 + SeekFlush verified "
        f"(C++/Rust diff={e5['max_parity_diff']:.2e})"
    )
    print(
        f"       (E6) Lossless DspLabPresetSnapshot & JSON round-trip verified "
        f"(same-backend={e6['same_backend_max_diff']:.2e}, C++->Rust={e6['cpp_to_rust_diff']:.2e}, "
        f"presets={e6['factory_presets_verified']})"
    )
    print(
        f"       (E7) Dynamic FX bypass PDC 72->0 impulse aligned & FDN tail < -60 dBFS "
        f"(rust={e7['tail_final_db']['rust']:.1f} dBFS, cpp={e7['tail_final_db']['cpp']:.1f} dBFS)"
    )
    print(
        f"       (Ref) dsplab_reference/v1 frame-locked ({ref['total_frames']}f) multi-timbral compare "
        f"(LUFS rust={ref['lufs_by_backend']['rust'][0]:.1f}->{ref['lufs_by_backend']['rust'][1]:.1f}, "
        f"cpp={ref['lufs_by_backend']['cpp'][0]:.1f}->{ref['lufs_by_backend']['cpp'][1]:.1f})"
    )


if __name__ == "__main__":
    main()
