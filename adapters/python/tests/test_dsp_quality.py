from __future__ import annotations

import json
import math
from pathlib import Path
import struct
import sys
import tempfile
import wave

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from dsplab_py import (
    FxParamId,
    GainStage,
    MidSideWidthStage,
    ParamId,
    PolySynthEngine,
    ProcessorChain,
    RenderEngine,
    SampleZonePlayer,
    SoftClipStage,
    StereoFxEngine,
    StreamingWavWriter,
    build_preroll_warp_markers,
    capabilities_list,
    extract_stem_mid_side_eq,
    load_preset,
    measure_aural_buffers,
    measure_aural_wav,
    quantized_pre_roll_beats,
    resample_wav,
    warp_wav_with_preroll,
)
from dsplab_py.pocket_adapters import _read_wav_stereo_f32, _write_wav_stereo_pcm16_exclusive

REPO_ROOT = Path(__file__).resolve().parents[3]
PRESETS_DIR = REPO_ROOT / "presets"


def _check_finite_and_stats(buf_l, buf_r) -> tuple[float, float]:
    """Return (peak, rms) while asserting all stereo samples are finite."""
    assert len(buf_l) == len(buf_r), "Stereo buffer length mismatch"
    peak = 0.0
    energy = 0.0
    for l, r in zip(buf_l, buf_r):
        assert math.isfinite(l) and math.isfinite(r), f"Non-finite sample detected: ({l}, {r})"
        peak = max(peak, abs(l), abs(r))
        energy += 0.5 * (l * l + r * r)
    rms = math.sqrt(energy / max(1, len(buf_l)))
    return peak, rms


def test_cpp_vs_rust_automated_cutoff_sweep_parity() -> float:
    """(a) C++ vs Rust parity across an automated cutoff, drive, and resonance sweep."""
    sr = 48_000.0
    duration = 0.5
    block_size = 128
    total_frames = int(round(duration * sr))
    num_blocks = (total_frames + block_size - 1) // block_size

    # Smooth block-wise automation curves
    cutoff_curve = [
        250.0 + 6000.0 * (0.5 - 0.5 * math.cos(2.0 * math.pi * i / max(1, num_blocks - 1)))
        for i in range(num_blocks)
    ]
    drive_curve = [1.2 + 2.8 * (i / max(1, num_blocks - 1)) for i in range(num_blocks)]
    res_curve = [0.9 + 2.5 * (i / max(1, num_blocks - 1)) for i in range(num_blocks)]

    midi = [
        (0.0, "on", 48, 0.8),
        (0.0, "on", 55, 0.75),
        (0.0, "on", 59, 0.75),
        (0.0, "on", 64, 0.7),
        (0.35, "off", 48, 0.0),
        (0.35, "off", 55, 0.0),
        (0.35, "off", 59, 0.0),
        (0.35, "off", 64, 0.0),
    ]
    automation = {
        "cutoff_hz": cutoff_curve,
        "drive": drive_curve,
        "resonance_q": res_curve,
    }

    with RenderEngine(sample_rate=sr, block_size=block_size, backend="rust") as eng_r:
        eng_r.set_param(ParamId.WAVEFORM, 1.0)
        rust_l, rust_r = eng_r.render(duration, midi_events=midi, automation=automation)

    with RenderEngine(sample_rate=sr, block_size=block_size, backend="cpp") as eng_c:
        eng_c.set_param(ParamId.WAVEFORM, 1.0)
        cpp_l, cpp_r = eng_c.render(duration, midi_events=midi, automation=automation)

    assert len(rust_l) == len(cpp_l) == total_frames
    peak_r, rms_r = _check_finite_and_stats(rust_l, rust_r)
    peak_c, rms_c = _check_finite_and_stats(cpp_l, cpp_r)
    assert rms_r > 0.01 and rms_c > 0.01, f"Expected audible sweep, got rms rust={rms_r}, cpp={rms_c}"
    assert peak_r < 4.0 and peak_c < 4.0, f"Unexpectedly high peak: rust={peak_r}, cpp={peak_c}"

    max_diff = 0.0
    for i in range(total_frames):
        max_diff = max(max_diff, abs(rust_l[i] - cpp_l[i]), abs(rust_r[i] - cpp_r[i]))

    assert max_diff < 1e-4, f"C++ vs Rust automated sweep parity diverged: max_diff={max_diff:.3e}"
    return max_diff


def test_render_engine_timed_chord_and_bounds() -> tuple[float, float]:
    """(b) RenderEngine timed chord rendering, envelope release decay, and finite bounds."""
    sr = 48_000.0
    duration = 0.6
    total_frames = int(round(duration * sr))

    midi = [
        (0.00, "on", 60, 0.85),
        (0.05, "on", 64, 0.80),
        (0.10, "on", 67, 0.75),
        (0.15, "on", 71, 0.70),
        (0.32, "off", 60, 0.0),
        (0.32, "off", 64, 0.0),
        (0.32, "off", 67, 0.0),
        (0.32, "off", 71, 0.0),
    ]

    with RenderEngine(sample_rate=sr, block_size=128, backend="rust") as eng:
        eng.set_param("attack_sec", 0.01)
        eng.set_param("release_sec", 0.08)
        eng.set_param("delay_mix", 0.0)
        eng.set_param(ParamId.FILTER_TYPE, 0.0)
        out_l, out_r = eng.render(
            duration,
            midi_events=midi,
            automation={
                "cutoff_hz": lambda t: 800.0 + 3200.0 * min(1.0, t / 0.3),
            },
        )

    assert len(out_l) == len(out_r) == total_frames
    peak, rms = _check_finite_and_stats(out_l, out_r)
    assert rms > 0.01, f"Expected audible timed chord, got rms={rms:.4f}"
    assert peak < 4.0, f"Peak exceeded safe bound: {peak:.4f}"

    # Verify hold section has more energy than late release tail
    hold_start, hold_end = int(0.18 * sr), int(0.30 * sr)
    tail_start, tail_end = int(0.52 * sr), total_frames
    _, hold_rms = _check_finite_and_stats(out_l[hold_start:hold_end], out_r[hold_start:hold_end])
    _, tail_rms = _check_finite_and_stats(out_l[tail_start:tail_end], out_r[tail_start:tail_end])
    assert hold_rms > tail_rms * 2.0, (
        f"Expected release tail decay: hold_rms={hold_rms:.4f}, tail_rms={tail_rms:.4f}"
    )

    # Also verify FILTER_TYPE = 1 (Ladder 24dB) stays finite and bounded on both backends
    for backend in ("rust", "cpp"):
        with RenderEngine(sample_rate=sr, block_size=128, backend=backend) as eng_l:
            eng_l.set_param(ParamId.FILTER_TYPE, 1.0)
            eng_l.set_param("cutoff_hz", 1200.0)
            eng_l.set_param("resonance_q", 2.5)
            l_buf, r_buf = eng_l.render(0.15, midi_events=[(0.0, "on", 57, 0.8)])
            l_peak, l_rms = _check_finite_and_stats(l_buf, r_buf)
            assert l_peak < 4.0 and l_rms > 0.005, (
                f"Ladder filter check failed on {backend}: peak={l_peak}, rms={l_rms}"
            )

    return peak, rms


def test_preset_loading() -> int:
    """(c) Preset loading against /Users/ryanpalermo/Projects/dsp-lab/presets/*.json."""
    preset_files = sorted(PRESETS_DIR.glob("*.json")) if PRESETS_DIR.is_dir() else []

    if preset_files:
        for preset_path in preset_files:
            with PolySynthEngine(sample_rate=48_000.0, backend="rust") as eng_r, PolySynthEngine(
                sample_rate=48_000.0, backend="cpp"
            ) as eng_c:
                meta_r = eng_r.load_preset(preset_path)
                meta_c = load_preset(eng_c, preset_path)
                assert meta_r["schema"] == "dsplab.preset/v1"
                assert meta_c["name"] == meta_r["name"]

                for note in (48, 55, 60, 64):
                    eng_r.note_on(note, 0.75)
                    eng_c.note_on(note, 0.75)

                rl, rr = eng_r.process(2048)
                cl, cr = eng_c.process(2048)
                r_peak, r_rms = _check_finite_and_stats(rl, rr)
                c_peak, c_rms = _check_finite_and_stats(cl, cr)
                assert r_rms > 1e-4 and c_rms > 1e-4, (
                    f"Preset {preset_path.name} produced silence: rust={r_rms}, cpp={c_rms}"
                )
                assert r_peak < 4.0 and c_peak < 4.0, (
                    f"Preset {preset_path.name} exceeded peak bound: rust={r_peak}, cpp={c_peak}"
                )
                if int(meta_r["params"].get("filter_type", 0)) == 0:
                    max_diff = max(
                        max(abs(a - b) for a, b in zip(rl, cl)),
                        max(abs(a - b) for a, b in zip(rr, cr)),
                    )
                    assert max_diff < 1e-4, (
                        f"Preset {preset_path.name} C++ vs Rust parity diverged: max_diff={max_diff:.3e}"
                    )
        return len(preset_files)

    # Fallback when presets/ has not been generated yet: verify load_preset on a temp file.
    sample_preset = {
        "schema": "dsplab.preset/v1",
        "name": "Temp Test Patch",
        "params": {
            "waveform": 1,
            "cutoff_hz": 1800.0,
            "resonance_q": 1.6,
            "filter_env_amount": 0.4,
            "lfo_rate_hz": 1.5,
            "lfo_depth": 0.12,
            "drive": 1.8,
            "attack_sec": 0.01,
            "decay_sec": 0.2,
            "sustain_level": 0.7,
            "release_sec": 0.25,
            "delay_time_sec": 0.25,
            "delay_feedback": 0.3,
            "delay_mix": 0.2,
            "master_gain": 0.35,
            "spectral_mode": 0,
            "spectral_threshold": 0.25,
            "spectral_mix": 1.0,
        },
    }
    with tempfile.TemporaryDirectory() as tmp:
        p = Path(tmp) / "temp_patch.json"
        p.write_text(json.dumps(sample_preset), encoding="utf-8")
        with PolySynthEngine(sample_rate=48_000.0, backend="rust") as eng:
            meta = eng.load_preset(p)
            assert meta["name"] == "Temp Test Patch"
            eng.note_on(60, 0.8)
            buf_l, buf_r = eng.process(1024)
            peak, rms = _check_finite_and_stats(buf_l, buf_r)
            assert rms > 1e-4 and peak < 4.0
    return 0


def test_processor_chain_and_properties() -> tuple[float, float]:
    """(d) Typed PolySynthEngine property setters and ProcessorChain stages."""
    # Unit-verify stage DSP behavior on deterministic stereo buffers
    dry_l = [0.6, -0.4, 0.2, -0.8]
    dry_r = [0.2, 0.4, -0.2, 0.0]

    # GainStage (+6.0206 dB ~= 2.0x)
    g_l, g_r = GainStage(6.020599913279624).process(
        *ProcessorChain().process_buffers(dry_l, dry_r)
    )
    assert abs(g_l[0] - 1.2) < 1e-4 and abs(g_r[0] - 0.4) < 1e-4

    # SoftClipStage bounds output strictly within (-1, 1)
    c_l, c_r = SoftClipStage(drive=3.0).process(g_l, g_r)
    c_peak, _ = _check_finite_and_stats(c_l, c_r)
    assert c_peak < 1.0, f"SoftClipStage exceeded unit bound: {c_peak}"

    # MidSideWidthStage: width=0 collapses to mono, width=1 is identity, width=2 widens side
    mono_l, mono_r = MidSideWidthStage(0.0).process(
        *ProcessorChain().process_buffers(dry_l, dry_r)
    )
    for l, r in zip(mono_l, mono_r):
        assert abs(l - r) < 1e-6, f"width=0 did not collapse to mono: ({l}, {r})"

    id_l, id_r = MidSideWidthStage(1.0).process(
        *ProcessorChain().process_buffers(dry_l, dry_r)
    )
    for a, b, c, d in zip(dry_l, id_l, dry_r, id_r):
        assert abs(a - b) < 1e-6 and abs(c - d) < 1e-6

    wide_l, wide_r = MidSideWidthStage(1.8).process(
        *ProcessorChain().process_buffers(dry_l, dry_r)
    )
    dry_side = max(abs(l - r) for l, r in zip(dry_l, dry_r))
    wide_side = max(abs(l - r) for l, r in zip(wide_l, wide_r))
    assert wide_side > dry_side * 1.5, f"Expected widened side energy: {wide_side} vs {dry_side}"

    # End-to-end ProcessorChain with PolySynthEngine + typed property setters
    with PolySynthEngine(sample_rate=48_000.0, backend="rust") as synth:
        synth.cutoff_hz = 1200.0
        synth.resonance_q = 1.4
        synth.drive = 1.8
        synth.filter_type = "svf"
        synth.unison_voices = 1
        synth.unison_detune_cents = 10.0
        synth.master_gain = 0.6

        assert abs(synth.cutoff_hz - 1200.0) < 1e-6
        assert abs(synth.resonance_q - 1.4) < 1e-6
        assert abs(synth.drive - 1.8) < 1e-6
        assert synth.filter_type == 0
        assert synth.unison_voices == 1
        assert abs(synth.unison_detune_cents - 10.0) < 1e-6
        assert abs(synth.master_gain - 0.6) < 1e-6

        synth.note_on(48, 0.85)
        synth.note_on(55, 0.8)

        chain = ProcessorChain(
            synth,
            [
                GainStage(gain_db=3.0),
                SoftClipStage(drive=1.6),
                MidSideWidthStage(width=1.25),
            ],
        )
        assert len(chain) == 3
        out_l, out_r = chain.process(2048)

    peak, rms = _check_finite_and_stats(out_l, out_r)
    assert rms > 0.01, f"Expected audible ProcessorChain output, got rms={rms:.4f}"
    assert peak < 2.0, f"ProcessorChain peak exceeded bound: {peak:.4f}"
    return peak, rms


def test_streaming_wav_writer() -> tuple[int, int]:
    """(e) O(1)-memory StreamingWavWriter RIFF/WAVE header, chunked streaming, and exact size."""
    sr = 48_000
    block_sizes = [256, 512, 333, 512, 127]
    expected_frames = sum(block_sizes)
    expected_data_bytes = expected_frames * 4  # 2 channels * 2 bytes (16-bit PCM)
    expected_file_size = 44 + expected_data_bytes

    with tempfile.TemporaryDirectory() as tmp:
        wav_path = Path(tmp) / "stream_out.wav"
        with PolySynthEngine(sample_rate=float(sr), backend="rust") as synth:
            synth.cutoff_hz = 1800.0
            synth.master_gain = 0.5
            synth.note_on(60, 0.8)
            synth.note_on(64, 0.75)

            chain = ProcessorChain(synth, [GainStage(0.0), SoftClipStage(1.2)])
            with StreamingWavWriter(wav_path, sr) as writer:
                for bs in block_sizes:
                    l_blk, r_blk = chain.process(bs)
                    written = writer.write_block(l_blk, r_blk)
                    assert written == bs
                assert writer.frames_written == expected_frames

        raw = wav_path.read_bytes()
        assert len(raw) == expected_file_size, (
            f"WAV file size mismatch: got {len(raw)}, expected {expected_file_size}"
        )

        # Verify raw RIFF/WAVE/fmt /data header fields
        (
            riff_id,
            riff_size,
            wave_id,
            fmt_id,
            fmt_size,
            audio_fmt,
            num_ch,
            wav_sr,
            byte_rate,
            block_align,
            bits_per_sample,
            data_id,
            data_size,
        ) = struct.unpack("<4sI4s4sIHHIIHH4sI", raw[:44])

        assert riff_id == b"RIFF"
        assert riff_size == 36 + expected_data_bytes
        assert wave_id == b"WAVE"
        assert fmt_id == b"fmt "
        assert fmt_size == 16
        assert audio_fmt == 1
        assert num_ch == 2
        assert wav_sr == sr
        assert byte_rate == sr * 4
        assert block_align == 4
        assert bits_per_sample == 16
        assert data_id == b"data"
        assert data_size == expected_data_bytes

        # Cross-check with Python stdlib wave reader
        with wave.open(str(wav_path), "rb") as wf:
            assert wf.getnchannels() == 2
            assert wf.getsampwidth() == 2
            assert wf.getframerate() == sr
            assert wf.getnframes() == expected_frames
            frames_bytes = wf.readframes(expected_frames)
            assert len(frames_bytes) == expected_data_bytes

        # Also verify ProcessorChain.render_to_wav() convenience helper
        wav_path_2 = Path(tmp) / "chain_render.wav"
        with PolySynthEngine(sample_rate=float(sr), backend="rust") as synth2:
            synth2.note_on(60, 0.75)
            chain2 = ProcessorChain(synth2, [GainStage(-3.0), MidSideWidthStage(1.2)])
            n_written = chain2.render_to_wav(wav_path_2, num_frames=1024, block_size=256)
            assert n_written == 1024
            assert wav_path_2.stat().st_size == 44 + 1024 * 4

    return expected_frames, expected_file_size


def test_unison_stereo_rendering_both_backends() -> dict[str, float]:
    """(f) 5-voice stereo unison rendering on both rust and cpp backends."""
    sr = 48_000.0
    frames = 4096
    spreads: dict[str, float] = {}

    for backend in ("rust", "cpp"):
        # Verify 1-voice unison stays mono-centered when delay is disabled
        with PolySynthEngine(sample_rate=sr, backend=backend) as mono_synth:
            mono_synth.set_param(ParamId.WAVEFORM, 1.0)
            mono_synth.set_param(ParamId.DELAY_MIX, 0.0)
            mono_synth.cutoff_hz = 2400.0
            mono_synth.unison_voices = 1
            mono_synth.unison_detune_cents = 18.0
            mono_synth.master_gain = 0.5
            mono_synth.note_on(57, 0.8)
            ml, mr = mono_synth.process(frames)
            mono_diff = max(abs(l - r) for l, r in zip(ml, mr))
            assert mono_diff < 1e-5, (
                f"Expected mono-centered 1-voice unison on {backend}, got max|L-R|={mono_diff:.3e}"
            )

        # Verify 5-voice unison produces audible, finite, true stereo width
        with PolySynthEngine(sample_rate=sr, backend=backend) as synth:
            synth.set_param(ParamId.WAVEFORM, 1.0)
            synth.set_param(ParamId.DELAY_MIX, 0.0)
            synth.cutoff_hz = 2400.0
            synth.resonance_q = 1.1
            synth.drive = 1.3
            synth.unison_voices = 5
            synth.unison_detune_cents = 18.0
            synth.master_gain = 0.5
            synth.note_on(48, 0.8)
            synth.note_on(55, 0.75)

            out_l, out_r = synth.process(frames)
            peak, rms = _check_finite_and_stats(out_l, out_r)
            assert rms > 0.01, f"5-voice unison on {backend} produced silence: rms={rms:.4f}"
            assert peak < 4.0, f"5-voice unison on {backend} exceeded peak bound: peak={peak:.4f}"

            stereo_spread = max(abs(l - r) for l, r in zip(out_l, out_r))
            assert stereo_spread > 1e-3, (
                f"Expected true stereo spread for 5-voice unison on {backend}, "
                f"got max|L-R|={stereo_spread:.3e}"
            )
            spreads[backend] = stereo_spread

    return spreads


def test_mpe_note_expression_both_backends() -> dict[str, float]:
    """(g) MPE per-note pitch-bend (+2 st) + timbre (+0.5) + pressure (+0.4) on rust and cpp."""
    sr = 48_000.0
    frames = 2048
    diffs: dict[str, float] = {}

    for backend in ("rust", "cpp"):
        with PolySynthEngine(sample_rate=sr, backend=backend) as base_synth:
            base_synth.set_param(ParamId.WAVEFORM, 1.0)
            base_synth.set_param(ParamId.DELAY_MIX, 0.0)
            base_synth.cutoff_hz = 1200.0
            base_synth.resonance_q = 1.2
            base_synth.master_gain = 0.5
            base_synth.note_on(60, 0.8)
            base_l, base_r = base_synth.process(frames)
            base_peak, base_rms = _check_finite_and_stats(base_l, base_r)
            assert base_rms > 0.01 and base_peak < 4.0

        with PolySynthEngine(sample_rate=sr, backend=backend) as expr_synth:
            expr_synth.set_param(ParamId.WAVEFORM, 1.0)
            expr_synth.set_param(ParamId.DELAY_MIX, 0.0)
            expr_synth.cutoff_hz = 1200.0
            expr_synth.resonance_q = 1.2
            expr_synth.master_gain = 0.5
            expr_synth.note_on(60, 0.8)
            expr_synth.set_note_expression(
                60, pitch_bend_semis=2.0, timbre=0.5, pressure=0.4
            )
            expr_l, expr_r = expr_synth.process(frames)
            expr_peak, expr_rms = _check_finite_and_stats(expr_l, expr_r)
            assert expr_rms > 0.01, (
                f"MPE expression on {backend} produced silence: rms={expr_rms:.4f}"
            )
            assert expr_peak < 4.0, (
                f"MPE expression on {backend} exceeded peak bound: peak={expr_peak:.4f}"
            )

        max_diff = max(
            max(abs(a - b) for a, b in zip(base_l, expr_l)),
            max(abs(a - b) for a, b in zip(base_r, expr_r)),
        )
        assert max_diff > 1e-3, (
            f"Expected MPE expression (+2 st, timbre=0.5, pressure=0.4) to alter output on "
            f"{backend}, got max_diff={max_diff:.3e}"
        )
        diffs[backend] = max_diff

    return diffs


def test_sustain_pedal_and_panic_both_backends() -> dict[str, tuple[float, float]]:
    """(h) CC64 sustain holds notes past note_off until set_sustain(False); panic() zeroes output."""
    sr = 48_000.0
    results: dict[str, tuple[float, float]] = {}

    for backend in ("rust", "cpp"):
        # Control without sustain: note releases quickly after note_off
        with PolySynthEngine(sample_rate=sr, backend=backend) as ctrl:
            ctrl.set_param(ParamId.WAVEFORM, 1.0)
            ctrl.set_param(ParamId.ATTACK_SEC, 0.005)
            ctrl.set_param(ParamId.DECAY_SEC, 0.02)
            ctrl.set_param(ParamId.SUSTAIN_LEVEL, 0.8)
            ctrl.set_param(ParamId.RELEASE_SEC, 0.02)
            ctrl.set_param(ParamId.DELAY_MIX, 0.0)
            ctrl.master_gain = 0.6
            ctrl.note_on(60, 0.85)
            ctrl.process(1024)
            ctrl.note_off(60)
            ctrl.process(4800)  # 100 ms > 20 ms release
            ctrl_l, ctrl_r = ctrl.process(1024)
            _, ctrl_rms = _check_finite_and_stats(ctrl_l, ctrl_r)
            assert ctrl_rms < 1e-3, (
                f"Expected note to decay without sustain on {backend}, got rms={ctrl_rms:.4e}"
            )

        # With CC64 sustain pedal down: note holds past note_off until set_sustain(False)
        with PolySynthEngine(sample_rate=sr, backend=backend) as synth:
            synth.set_param(ParamId.WAVEFORM, 1.0)
            synth.set_param(ParamId.ATTACK_SEC, 0.005)
            synth.set_param(ParamId.DECAY_SEC, 0.02)
            synth.set_param(ParamId.SUSTAIN_LEVEL, 0.8)
            synth.set_param(ParamId.RELEASE_SEC, 0.02)
            synth.set_param(ParamId.DELAY_MIX, 0.0)
            synth.master_gain = 0.6

            synth.set_sustain(True)
            synth.note_on(60, 0.85)
            synth.process(1024)
            synth.note_off(60)
            synth.process(4800)  # 100 ms past note_off while CC64 held
            held_l, held_r = synth.process(1024)
            _, held_rms = _check_finite_and_stats(held_l, held_r)
            assert held_rms > 0.02 and held_rms > ctrl_rms * 20.0, (
                f"Expected CC64 sustain to hold note on {backend}, got held_rms={held_rms:.4f}"
            )

            # Lift sustain pedal -> voice transitions to release and decays
            synth.set_sustain(False)
            synth.process(4800)
            rel_l, rel_r = synth.process(1024)
            _, rel_rms = _check_finite_and_stats(rel_l, rel_r)
            assert rel_rms < held_rms * 0.05, (
                f"Expected note release after set_sustain(False) on {backend}: "
                f"held_rms={held_rms:.4f}, rel_rms={rel_rms:.4f}"
            )

            # Verify seek_flush() fades out sustained voices + delay tail within ~10 ms
            synth.set_param(ParamId.DELAY_MIX, 0.35)
            synth.set_param(ParamId.RELEASE_SEC, 1.2)
            synth.set_sustain(True)
            synth.note_on(60, 0.85)
            synth.note_on(64, 0.85)
            synth.process(2048)
            synth.seek_flush()
            synth.process(384)  # ~8 ms fast flush window
            flush_l, flush_r = synth.process(256)
            flush_peak, _ = _check_finite_and_stats(flush_l, flush_r)
            assert flush_peak < 1e-4, (
                f"Expected seek_flush() to clear output within ~8 ms on {backend}, "
                f"got peak={flush_peak:.4e}"
            )

            # Verify panic() immediately zeroes output (all voices, filters, delays, ramps)
            synth.set_sustain(True)
            synth.note_on(48, 0.9)
            synth.note_on(55, 0.9)
            synth.note_on(60, 0.9)
            pre_l, pre_r = synth.process(2048)
            _, pre_rms = _check_finite_and_stats(pre_l, pre_r)
            assert pre_rms > 0.02

            synth.panic()
            panic_l, panic_r = synth.process(512)
            panic_peak, _ = _check_finite_and_stats(panic_l, panic_r)
            assert panic_peak <= 1e-7, (
                f"Expected panic() to immediately zero output on {backend}, "
                f"got peak={panic_peak:.4e}"
            )
            results[backend] = (held_rms, panic_peak)

    return results


def test_stereo_fx_engine_both_backends() -> dict[str, tuple[int, float, float]]:
    """(i) StereoFxEngine latency > 0, bounded limiter output, and sustained 8x8 FDN Reverb tail."""
    sr = 48_000.0
    stats: dict[str, tuple[int, float, float]] = {}

    hot_frames = 2048
    hot_l = [2.5 * math.sin(2.0 * math.pi * 220.0 * i / sr) for i in range(hot_frames)]
    hot_r = [2.5 * math.sin(2.0 * math.pi * 330.0 * i / sr) for i in range(hot_frames)]

    burst_frames = 2048
    burst_l = [0.65 * math.sin(2.0 * math.pi * 330.0 * i / sr) for i in range(burst_frames)]
    burst_r = [0.65 * math.sin(2.0 * math.pi * 440.0 * i / sr) for i in range(burst_frames)]

    for backend in ("rust", "cpp"):
        with StereoFxEngine(sample_rate=sr, max_block_size=512, backend=backend) as fx:
            latency = fx.latency_samples
            tail = fx.tail_samples
            assert latency > 0, f"Expected lookahead latency_samples > 0 on {backend}, got {latency}"
            assert tail > 0, f"Expected tail_samples > 0 on {backend}, got {tail}"

            # 1. Verify lookahead brickwall limiter ceiling bounds hot input (+8 dBFS -> <= -3 dBFS)
            fx.set_param(FxParamId.CHORUS_MIX, 0.0)
            fx.set_param(FxParamId.PHASER_MIX, 0.0)
            fx.set_param(FxParamId.COMP_THRESH_DB, -12.0)
            fx.set_param(FxParamId.COMP_RATIO, 4.0)
            fx.set_param(FxParamId.LIMITER_CEILING_DB, -3.0)
            fx.set_param(FxParamId.REVERB_MIX, 0.0)

            lim_l, lim_r = fx.process(hot_l, hot_r)
            assert len(lim_l) == len(lim_r) == hot_frames
            lim_peak, lim_rms = _check_finite_and_stats(lim_l, lim_r)
            assert lim_rms > 0.02, f"Limiter output silent on {backend}: rms={lim_rms:.4f}"
            assert lim_peak <= 0.85, (
                f"Expected -3 dB (~0.708) brickwall limiter bound on {backend}, "
                f"got peak={lim_peak:.4f} from 2.5 input"
            )

            # 2. Verify full chain + sustained 8x8 FDN Reverb tail energy after dry input stops
            fx.reset()
            fx.set_param(StereoFxEngine.CHORUS_MIX, 0.25)
            fx.set_param(StereoFxEngine.PHASER_MIX, 0.15)
            fx.set_param(StereoFxEngine.COMP_THRESH_DB, -10.0)
            fx.set_param(StereoFxEngine.COMP_RATIO, 3.0)
            fx.set_param(StereoFxEngine.LIMITER_CEILING_DB, -0.5)
            fx.set_param(StereoFxEngine.REVERB_MIX, 0.55)
            fx.set_param(StereoFxEngine.REVERB_DECAY, 0.85)
            fx.set_param(StereoFxEngine.REVERB_DAMPING, 0.30)

            wet_l, wet_r = fx.process(burst_l, burst_r)
            wet_peak, wet_rms = _check_finite_and_stats(wet_l, wet_r)
            assert wet_rms > 0.01 and wet_peak <= 1.05

            # Flush lookahead dry buffer first, then measure pure 8x8 FDN Reverb tail energy
            flush_zeros = [0.0] * (latency + 512)
            fx.process(flush_zeros, flush_zeros)

            zeros_4k = [0.0] * 4096
            tail_l, tail_r = fx.process(zeros_4k, zeros_4k)
            tail_peak, tail_rms = _check_finite_and_stats(tail_l, tail_r)
            assert tail_rms > 1e-4, (
                f"Expected sustained 8x8 FDN Reverb tail energy after dry input stopped on "
                f"{backend}, got tail_rms={tail_rms:.4e}"
            )
            assert tail_peak <= 1.05

            # Verify FDN reverb tail decays stably over subsequent silence
            zeros_12k = [0.0] * 12_288
            late_l, late_r = fx.process(zeros_12k, zeros_12k)
            _, late_rms = _check_finite_and_stats(late_l, late_r)
            assert late_rms < tail_rms, (
                f"Expected FDN reverb tail to decay on {backend}: "
                f"tail_rms={tail_rms:.4e}, late_rms={late_rms:.4e}"
            )
            stats[backend] = (latency, lim_peak, tail_rms)

    return stats


def test_sample_zone_player_both_backends() -> dict[str, tuple[int, float, float]]:
    """(j) SampleZonePlayer [start_frame, end_frame) slicing, choke groups, and 0% velocity gain."""
    sr = 48_000.0
    stats: dict[str, tuple[int, float, float]] = {}

    # 500-frame source buffer with sentinels outside half-open slice [100, 300) (exact 200 frames)
    src_l = [0.95] * 100 + [0.50] * 200 + [-0.95] * 200
    src_r = [0.95] * 100 + [0.25] * 200 + [-0.95] * 200

    # Open vs closed hi-hat pads sharing choke_group=1
    open_hat = [0.6 * math.sin(2.0 * math.pi * 820.0 * i / sr) for i in range(4000)]
    closed_hat = [0.35 * math.sin(2.0 * math.pi * 1900.0 * i / sr) for i in range(80)]

    for backend in ("rust", "cpp"):
        with SampleZonePlayer(sample_rate=sr, max_block_size=256, backend=backend) as sampler:
            # 1. Exact [100, 300) window slicing + velocity_sensitivity=0.0 fixed-receiver-volume
            sampler.load_zone(
                midi_key=36,
                pcm_l=src_l,
                pcm_r=src_r,
                start_frame=100,
                end_frame=300,
                one_shot=True,
                choke_group=0,
                velocity_sensitivity=0.0,
                fade_in_frames=0,
                fade_out_frames=0,
            )

            sampler.note_on(36, 0.25)
            v25_l, v25_r = sampler.process(256)
            _check_finite_and_stats(v25_l, v25_r)

            active_indices = [i for i, x in enumerate(v25_l) if abs(x) > 1e-5]
            assert len(active_indices) == 200 and active_indices[0] == 0 and active_indices[-1] == 199, (
                f"Expected exact 200-frame [100, 300) slice on {backend}, "
                f"got {len(active_indices)} active frames"
            )
            for i in range(200):
                assert abs(v25_l[i] - 0.50) < 1e-4 and abs(v25_r[i] - 0.25) < 1e-4, (
                    f"Slice sample mismatch at frame {i} on {backend}: ({v25_l[i]}, {v25_r[i]})"
                )
            for i in range(200, 256):
                assert abs(v25_l[i]) < 1e-6 and abs(v25_r[i]) < 1e-6, (
                    f"Non-zero sample past end_frame at {i} on {backend}: ({v25_l[i]}, {v25_r[i]})"
                )

            # Trigger again at velocity=1.0: velocity_sensitivity=0.0 must match velocity=0.25!
            sampler.note_on(36, 1.0)
            v100_l, v100_r = sampler.process(256)
            _check_finite_and_stats(v100_l, v100_r)
            max_vel_diff = max(
                max(abs(a - b) for a, b in zip(v25_l, v100_l)),
                max(abs(a - b) for a, b in zip(v25_r, v100_r)),
            )
            assert max_vel_diff < 1e-6, (
                f"velocity_sensitivity=0.0 violated fixed-receiver-volume contract on {backend}: "
                f"max_diff(vel=0.25 vs 1.0)={max_vel_diff:.3e}"
            )

            # 2. Choke-group silencing when a second pad in choke_group=1 fires
            sampler.load_zone(
                midi_key=42,
                pcm_l=open_hat,
                pcm_r=open_hat,
                start_frame=0,
                end_frame=4000,
                one_shot=True,
                choke_group=1,
                velocity_sensitivity=0.0,
            )
            sampler.load_zone(
                midi_key=44,
                pcm_l=closed_hat,
                pcm_r=closed_hat,
                start_frame=0,
                end_frame=80,
                one_shot=True,
                choke_group=1,
                velocity_sensitivity=0.0,
            )

            sampler.note_on(42, 0.9)
            pre_l, pre_r = sampler.process(256)
            _, pre_rms = _check_finite_and_stats(pre_l, pre_r)
            assert pre_rms > 0.15, f"Expected audible open hat on {backend}, got rms={pre_rms:.4f}"

            # Fire closed hat in choke_group=1 -> chokes open hat cleanly (~3 ms fast-kill ramp)
            sampler.note_on(44, 0.9)
            trans_l, trans_r = sampler.process(400)
            trans_peak, _ = _check_finite_and_stats(trans_l, trans_r)
            assert trans_peak < 1.5

            # Open hat had >3300 frames remaining, so without choke it would ring loudly; verify silent!
            post_l, post_r = sampler.process(512)
            post_peak, _ = _check_finite_and_stats(post_l, post_r)
            assert post_peak < 1e-5, (
                f"Expected choke_group=1 to silence choked pad on {backend}, "
                f"got post_peak={post_peak:.3e}"
            )
            stats[backend] = (len(active_indices), max_vel_diff, post_peak)

    return stats


def _dft_tone_amplitude(samples, sr: float, freq_hz: float) -> float:
    """Compute exact normalized DFT amplitude at `freq_hz` over `samples`."""
    n = len(samples)
    assert n > 0
    omega = 2.0 * math.pi * freq_hz / sr
    re = 0.0
    im = 0.0
    cos_fn = math.cos
    sin_fn = math.sin
    for i, x in enumerate(samples):
        ang = omega * i
        re += x * cos_fn(ang)
        im -= x * sin_fn(ang)
    return 2.0 * math.hypot(re, im) / n


def _estimate_dominant_freq_hz(samples, sr: float) -> tuple[float, float]:
    """Return `(zero_crossing_hz, dft_peak_hz)` on a steady-state sinusoidal slice."""
    crossings: list[float] = []
    for i in range(len(samples) - 1):
        y0 = samples[i]
        y1 = samples[i + 1]
        if y0 <= 0.0 < y1:
            frac = -y0 / (y1 - y0) if (y1 - y0) != 0.0 else 0.0
            crossings.append(i + frac)
    assert len(crossings) >= 4, "Expected sinusoidal upward zero crossings"
    zc_hz = ((len(crossings) - 1) * sr) / (crossings[-1] - crossings[0])

    #Hann-windowed sub-slice for fine Goertzel/DFT sweep around 360..520 Hz
    win_len = min(len(samples), 16_384)
    windowed = [
        samples[i] * (0.5 - 0.5 * math.cos(2.0 * math.pi * i / max(1, win_len - 1)))
        for i in range(win_len)
    ]
    best_coarse_hz = 440.0
    best_coarse_amp = -1.0
    for f_int in range(360, 521, 2):
        amp = _dft_tone_amplitude(windowed, sr, float(f_int))
        if amp > best_coarse_amp:
            best_coarse_amp = amp
            best_coarse_hz = float(f_int)

    best_fine_hz = best_coarse_hz
    best_fine_amp = best_coarse_amp
    for step in range(-12, 13):
        cand_hz = best_coarse_hz + 0.25 * step
        amp = _dft_tone_amplitude(windowed, sr, cand_hz)
        if amp > best_fine_amp:
            best_fine_amp = amp
            best_fine_hz = cand_hz

    return zc_hz, best_fine_hz


def test_sinc_resample_wav_both_backends() -> dict[str, float]:
    """(k) resample_wav (dsplab_sinc/v1): 44.1k -> 48k -> 44.1k SNR > 55 dB, SHA-256 receipt, overwrite refusal."""
    caps = capabilities_list()
    assert caps["schema"] == "dsplab.capabilities/v1"
    for required_profile in (
        "dsplab_sinc/v1",
        "dsplab_pvoc_transient/v1",
        "dsplab_aural_measure/v1",
        "dsplab_stem_eq/v1",
        "dsplab_reference/v1",
    ):
        assert required_profile in caps["profiles"], f"Missing profile {required_profile}"
    for b_name in ("rust", "cpp"):
        assert caps["backends"][b_name]["available"], f"Backend {b_name} unavailable in capabilities_list()"
        assert caps["backends"][b_name]["wave5_ready"], f"Backend {b_name} missing Wave 5 symbols"

    sr_44k = 44_100
    sr_48k = 48_000
    frames_44k = 22_050  # 0.5 s exact
    src_l = [0.85 * math.sin(2.0 * math.pi * 1000.0 * i / sr_44k) for i in range(frames_44k)]
    src_r = [0.85 * math.cos(2.0 * math.pi * 1000.0 * i / sr_44k) for i in range(frames_44k)]

    snrs: dict[str, float] = {}
    with tempfile.TemporaryDirectory() as tmp:
        tmp_dir = Path(tmp)
        in_wav = tmp_dir / "sine_1k_44k.wav"
        _write_wav_stereo_pcm16_exclusive(in_wav, src_l, src_r, sr_44k)
        ref_l, ref_r, ref_sr = _read_wav_stereo_f32(in_wav)
        assert ref_sr == sr_44k and len(ref_l) == frames_44k

        # Also verify IEEE float32 WAV input decoding works cleanly
        float_wav = tmp_dir / "sine_f32.wav"
        n_f32 = 1024
        f32_payload = struct.pack(
            f"<{n_f32 * 2}f",
            *[v for i in range(n_f32) for v in (src_l[i], src_r[i])],
        )
        f32_hdr = struct.pack(
            "<4sI4s4sIHHIIHH4sI",
            b"RIFF",
            36 + len(f32_payload),
            b"WAVE",
            b"fmt ",
            16,
            3,  # IEEE float
            2,
            sr_44k,
            sr_44k * 8,
            8,
            32,
            b"data",
            len(f32_payload),
        )
        float_wav.write_bytes(f32_hdr + f32_payload)
        f32_out = tmp_dir / "sine_f32_48k.wav"
        f32_rec = resample_wav(float_wav, f32_out, sr_48k, backend="rust")
        assert f32_rec["output_frames"] == round(n_f32 * sr_48k / sr_44k)

        for backend in ("rust", "cpp"):
            # Verify FileExistsError overwrite refusal before any mutation
            existing_target = tmp_dir / f"existing_{backend}.wav"
            sentinel_bytes = b"DO_NOT_OVERWRITE"
            existing_target.write_bytes(sentinel_bytes)
            raised = False
            try:
                resample_wav(in_wav, existing_target, sr_48k, backend=backend)
            except FileExistsError:
                raised = True
            assert raised, f"Expected FileExistsError when output_path exists ({backend})"
            assert existing_target.read_bytes() == sentinel_bytes

            mid_48k = tmp_dir / f"mid_48k_{backend}.wav"
            rt_44k = tmp_dir / f"roundtrip_44k_{backend}.wav"
            rec_up = resample_wav(in_wav, mid_48k, sr_48k, backend=backend)
            rec_dn = resample_wav(mid_48k, rt_44k, sr_44k, backend=backend)

            for rec in (rec_up, rec_dn):
                assert rec["schema"] == "dsplab.dsp-resample/v1"
                assert rec["profile"] == "dsplab_sinc/v1"
                assert rec["backend"] == backend
                assert rec["human_listening"] == "not_performed"
                assert len(rec["input_sha256"]) == 64
                assert len(rec["output_sha256"]) == 64
                assert rec["input_sha256"] != rec["output_sha256"]

            assert rec_up["src_sr"] == sr_44k and rec_up["target_sr"] == sr_48k
            assert rec_up["input_frames"] == frames_44k and rec_up["output_frames"] == 24_000
            assert rec_dn["input_sha256"] == rec_up["output_sha256"]
            assert rec_dn["output_frames"] == frames_44k

            out_l, out_r, out_sr = _read_wav_stereo_f32(rt_44k)
            assert out_sr == sr_44k and len(out_l) == frames_44k
            _check_finite_and_stats(out_l, out_r)

            guard = 512
            sig_pow = 0.0
            err_pow = 0.0
            for i in range(guard, frames_44k - guard):
                dl = out_l[i] - ref_l[i]
                dr = out_r[i] - ref_r[i]
                sig_pow += ref_l[i] * ref_l[i] + ref_r[i] * ref_r[i]
                err_pow += dl * dl + dr * dr
            snr_db = 10.0 * math.log10(sig_pow / max(1e-20, err_pow))
            assert snr_db > 55.0, (
                f"Expected 44.1k->48k->44.1k 16-bit WAV SNR > 55 dB on {backend}, got {snr_db:.2f} dB"
            )
            snrs[backend] = snr_db

    return snrs


def test_pvoc_warp_wav_with_preroll_both_backends() -> dict[str, tuple[float, float]]:
    """(l) warp_wav_with_preroll (dsplab_pvoc_transient/v1): 0.8x & 1.25x preserve 440 Hz within +-8 Hz."""
    assert quantized_pre_roll_beats(8.0, 4) == 8
    assert quantized_pre_roll_beats(6.5, 4) == 4
    assert quantized_pre_roll_beats(3.5, 4) == 0
    assert quantized_pre_roll_beats(0.0, 4) == 0

    markers_test = build_preroll_warp_markers(4.0, 8.0, 120.0)
    assert len(markers_test) >= 12
    assert any(
        m["is_anchor"] and abs(m["beat_time"] - 4.0) < 1e-7 and abs(m["arrangement_qn"]) < 1e-7
        for m in markers_test
    )

    sr = 48_000
    # 4.0 s @ 120 BPM = 8 beats total (4 beats available before start_sec=2.0 + 4 beats body)
    total_frames = sr * 4
    tone_l = [0.70 * math.sin(2.0 * math.pi * 440.0 * i / sr) for i in range(total_frames)]
    tone_r = [0.70 * math.cos(2.0 * math.pi * 440.0 * i / sr) for i in range(total_frames)]

    freqs: dict[str, tuple[float, float]] = {}
    with tempfile.TemporaryDirectory() as tmp:
        tmp_dir = Path(tmp)
        src_wav = tmp_dir / "tone_440_120bpm.wav"
        _write_wav_stereo_pcm16_exclusive(src_wav, tone_l, tone_r, sr)

        for backend in ("rust", "cpp"):
            # Verify FileExistsError overwrite refusal
            existing_out = tmp_dir / f"warp_exists_{backend}.wav"
            existing_out.write_bytes(b"NO_CLOBBER")
            raised = False
            try:
                warp_wav_with_preroll(src_wav, existing_out, 120.0, 150.0, backend=backend)
            except FileExistsError:
                raised = True
            assert raised, f"Expected FileExistsError in warp_wav_with_preroll ({backend})"

            # 1) 120 BPM -> 150 BPM (stretch_ratio = 0.8x), start_sec=2.0 (4 beats in), preferred=6.0 -> pre_roll=4
            fast_wav = tmp_dir / f"warped_150bpm_{backend}.wav"
            rec_fast = warp_wav_with_preroll(
                src_wav,
                fast_wav,
                src_bpm=120.0,
                target_bpm=150.0,
                start_sec=2.0,
                duration_beats=4.0,
                preferred_pre_beats=6.0,
                beats_per_bar=4,
                backend=backend,
            )
            assert rec_fast["schema"] == "dsplab.dsp-preroll-warp/v1"
            assert rec_fast["profile"] == "dsplab_pvoc_transient/v1"
            assert rec_fast["backend"] == backend
            assert rec_fast["human_listening"] == "not_performed"
            assert rec_fast["pre_roll_beats"] == 4 and rec_fast["pre_roll_beats"] % 4 == 0
            assert abs(rec_fast["stretch_ratio"] - 0.8) < 1e-6
            assert abs(rec_fast["output_frames"] - round(total_frames * 0.8)) <= 4
            assert len(rec_fast["warp_markers"]) >= 6
            assert any(
                m["is_anchor"] and abs(m["beat_time"] - 4.0) < 1e-6
                for m in rec_fast["warp_markers"]
            )

            fast_l, fast_r, fast_sr = _read_wav_stereo_f32(fast_wav)
            assert fast_sr == sr
            _, fast_rms = _check_finite_and_stats(fast_l, fast_r)
            assert fast_rms > 0.1
            fast_zc_hz, fast_dft_hz = _estimate_dominant_freq_hz(fast_l[4096:-4096], float(sr))
            assert abs(fast_zc_hz - 440.0) <= 8.0 and abs(fast_dft_hz - 440.0) <= 8.0, (
                f"0.8x phase-vocoder pitch drifted on {backend}: zc={fast_zc_hz:.2f} Hz, dft={fast_dft_hz:.2f} Hz"
            )

            # 2) 120 BPM -> 96 BPM (stretch_ratio = 1.25x), start_sec=2.0, preferred=8.0 -> pre_roll=4
            slow_wav = tmp_dir / f"warped_96bpm_{backend}.wav"
            rec_slow = warp_wav_with_preroll(
                src_wav,
                slow_wav,
                src_bpm=120.0,
                target_bpm=96.0,
                start_sec=2.0,
                duration_beats=4.0,
                preferred_pre_beats=8.0,
                beats_per_bar=4,
                backend=backend,
            )
            assert rec_slow["pre_roll_beats"] == 4
            assert abs(rec_slow["stretch_ratio"] - 1.25) < 1e-6
            assert abs(rec_slow["output_frames"] - round(total_frames * 1.25)) <= 4
            assert len(rec_slow["warp_markers"]) >= 6

            slow_l, slow_r, slow_sr = _read_wav_stereo_f32(slow_wav)
            assert slow_sr == sr
            _, slow_rms = _check_finite_and_stats(slow_l, slow_r)
            assert slow_rms > 0.1
            slow_zc_hz, slow_dft_hz = _estimate_dominant_freq_hz(slow_l[4096:-4096], float(sr))
            assert abs(slow_zc_hz - 440.0) <= 8.0 and abs(slow_dft_hz - 440.0) <= 8.0, (
                f"1.25x phase-vocoder pitch drifted on {backend}: zc={slow_zc_hz:.2f} Hz, dft={slow_dft_hz:.2f} Hz"
            )
            freqs[backend] = (fast_dft_hz, slow_dft_hz)

    return freqs


def test_aural_measure_both_backends() -> dict[str, tuple[float, float]]:
    """(m) measure_aural_buffers (dsplab_aural_measure/v1): BS.1770-4 LUFS & +45 deg fs/4 > 2.5 dBTP."""
    sr = 48_000.0
    frames_sine = int(3.5 * sr)  # 3.5 s covers 400 ms momentary, 3.0 s short-term, and gated integrated
    # In ITU-R BS.1770-4, Stage 1 (+4 dB shelf @ 1682 Hz) has +0.691 dB gain at 1 kHz, cancelling the
    # -0.691 constant so a 0 dBFS stereo 1 kHz sine measures 0.00 +- 0.15 LUFS, while a -0.691 dBFS
    # stereo 1 kHz sine (and a 0 dBFS 250 Hz stereo sine) measures -0.691 +- 0.15 LUFS.
    sine_1k_0dbfs = [math.sin(2.0 * math.pi * 1000.0 * i / sr) for i in range(frames_sine)]
    amp_m0691 = 10.0 ** (-0.691 / 20.0)
    sine_1k_cal = [amp_m0691 * x for x in sine_1k_0dbfs]

    # ITU-R BS.1770-4 Annex 2 0-dBFS-sample-normalized +45 deg fs/4 cosine ([+1, -1, -1, +1, ...] -> +3.01 dBTP)
    frames_tp = 24_000
    cos_fs4_45deg = [
        math.sqrt(2.0) * math.cos(0.5 * math.pi * i + 0.25 * math.pi)
        for i in range(frames_tp)
    ]
    assert max(abs(x) for x in cos_fs4_45deg) <= 1.00001

    results: dict[str, tuple[float, float]] = {}
    lufs_0dbfs_by_backend: dict[str, float] = {}
    for backend in ("rust", "cpp"):
        m_0db = measure_aural_buffers(sine_1k_0dbfs, sine_1k_0dbfs, sr, backend=backend)
        assert m_0db["schema"] == "dsplab.aural-measurement/v1"
        assert m_0db["profile"] == "dsplab_aural_measure/v1"
        assert m_0db["evidence_kind"] == "measurement"
        assert m_0db["coverage"] == {
            "start_frame": 0,
            "end_frame": frames_sine,
            "sample_rate_hz": sr,
        }
        lufs_0 = m_0db["integrated_lufs"]
        assert abs(lufs_0 - 0.0) <= 0.15, (
            f"Expected 0 dBFS stereo 1 kHz sine integrated_lufs within 0.00 +- 0.15 LUFS (BS.1770-4 "
            f"+0.691 dB K-weight @ 1 kHz) on {backend}, got {lufs_0:.4f} LUFS"
        )
        lufs_0dbfs_by_backend[backend] = lufs_0
        assert math.isfinite(m_0db["max_momentary_lufs"])
        assert math.isfinite(m_0db["max_short_term_lufs"])
        assert 850.0 <= m_0db["spectral_centroid_hz"] <= 1150.0, (
            f"Expected 1 kHz spectral centroid near 1000 Hz on {backend}, got {m_0db['spectral_centroid_hz']:.1f}"
        )
        assert m_0db["mean_spectral_flux"] >= 0.0

        m_cal = measure_aural_buffers(sine_1k_cal, sine_1k_cal, sr, backend=backend)
        lufs_cal = m_cal["integrated_lufs"]
        assert abs(lufs_cal - (-0.691)) <= 0.15, (
            f"Expected -0.691 dBFS stereo 1 kHz sine integrated_lufs within -0.691 +- 0.15 on {backend}, "
            f"got {lufs_cal:.4f} LUFS"
        )

        m_tp = measure_aural_buffers(cos_fs4_45deg, cos_fs4_45deg, sr, backend=backend)
        assert m_tp["evidence_kind"] == "measurement"
        dbtp = m_tp["true_peak_dbtp"]
        assert dbtp > 2.5, (
            f"Expected +45 deg fs/4 cosine true_peak_dbtp > 2.5 dBTP on {backend}, got {dbtp:.3f} dBTP"
        )
        assert 0 <= m_tp["true_peak_frame"] < frames_tp
        results[backend] = (lufs_cal, dbtp)

    lufs_parity = max(
        abs(results["rust"][0] - results["cpp"][0]),
        abs(lufs_0dbfs_by_backend["rust"] - lufs_0dbfs_by_backend["cpp"]),
    )
    assert lufs_parity < 0.05, (
        f"C++ vs Rust integrated_lufs diverged by {lufs_parity:.4f} LU (expected < 0.05 LU)"
    )

    # Also verify measure_aural_wav sub-range coverage & input_sha256
    with tempfile.TemporaryDirectory() as tmp:
        wav_p = Path(tmp) / "aural_sub.wav"
        sub_sig = [0.5 * x for x in sine_1k_0dbfs[:48_000]]
        _write_wav_stereo_pcm16_exclusive(wav_p, sub_sig, sub_sig, int(sr))
        m_wav = measure_aural_wav(wav_p, start_frame=4800, end_frame=43_200, backend="rust")
        assert m_wav["evidence_kind"] == "measurement"
        assert m_wav["coverage"] == {
            "start_frame": 4800,
            "end_frame": 43_200,
            "sample_rate_hz": sr,
        }
        assert len(m_wav["input_sha256"]) == 64

    return results


def test_stem_eq_mid_side_both_backends() -> dict[str, tuple[float, float]]:
    """(n) extract_stem_mid_side_eq (dsplab_stem_eq/v1): Mid=440 Hz vs Side=1760 Hz > 40 dB isolation."""
    sr = 48_000
    frames = 48_000  # 1.0 s
    comp_l: list[float] = []
    comp_r: list[float] = []
    for i in range(frames):
        mid = 0.45 * math.sin(2.0 * math.pi * 440.0 * i / sr)
        side = 0.45 * math.sin(2.0 * math.pi * 1760.0 * i / sr)
        comp_l.append(mid + side)
        comp_r.append(mid - side)

    # Interior [4800 : 43200] = 38,400 frames = 0.8 s -> exact integer cycles for 440 Hz (352) & 1760 Hz (1408)
    s0, s1 = 4800, 43_200
    isolations: dict[str, tuple[float, float]] = {}

    with tempfile.TemporaryDirectory() as tmp:
        tmp_dir = Path(tmp)
        comp_wav = tmp_dir / "composite_ms.wav"
        _write_wav_stereo_pcm16_exclusive(comp_wav, comp_l, comp_r, sr)

        for backend in ("rust", "cpp"):
            existing = tmp_dir / f"stem_exists_{backend}.wav"
            existing.write_bytes(b"KEEP")
            raised = False
            try:
                extract_stem_mid_side_eq(comp_wav, existing, backend=backend)
            except FileExistsError:
                raised = True
            assert raised, f"Expected FileExistsError in extract_stem_mid_side_eq ({backend})"

            mid_wav = tmp_dir / f"mid_only_{backend}.wav"
            rec_mid = extract_stem_mid_side_eq(
                comp_wav,
                mid_wav,
                hp_hz=0.0,
                lp_hz=900.0,
                mid_gain=1.0,
                side_gain=0.0,
                backend=backend,
            )
            assert rec_mid["schema"] == "dsplab.stem-eq/v1"
            assert rec_mid["profile"] == "dsplab_stem_eq/v1"
            assert rec_mid["backend"] == backend
            assert rec_mid["human_listening"] == "not_performed"
            assert len(rec_mid["input_sha256"]) == 64 and len(rec_mid["output_sha256"]) == 64

            ml, mr, msr = _read_wav_stereo_f32(mid_wav)
            assert msr == sr and len(ml) == frames
            _check_finite_and_stats(ml, mr)
            mid_amp_440 = _dft_tone_amplitude(ml[s0:s1], float(sr), 440.0)
            mid_amp_1760 = _dft_tone_amplitude(ml[s0:s1], float(sr), 1760.0)
            mid_iso_db = 20.0 * math.log10(max(1e-12, mid_amp_440) / max(1e-12, mid_amp_1760))
            assert mid_iso_db > 40.0, (
                f"Expected Mid stem 440-vs-1760 Hz isolation > 40 dB on {backend}, got {mid_iso_db:.2f} dB"
            )

            side_wav = tmp_dir / f"side_only_{backend}.wav"
            rec_side = extract_stem_mid_side_eq(
                comp_wav,
                side_wav,
                hp_hz=900.0,
                lp_hz=0.0,
                mid_gain=0.0,
                side_gain=1.0,
                backend=backend,
            )
            assert rec_side["schema"] == "dsplab.stem-eq/v1"
            sl, sr_buf, _ = _read_wav_stereo_f32(side_wav)
            _check_finite_and_stats(sl, sr_buf)
            side_amp_1760 = _dft_tone_amplitude(sl[s0:s1], float(sr), 1760.0)
            side_amp_440 = _dft_tone_amplitude(sl[s0:s1], float(sr), 440.0)
            side_iso_db = 20.0 * math.log10(max(1e-12, side_amp_1760) / max(1e-12, side_amp_440))
            assert side_iso_db > 40.0, (
                f"Expected Side stem 1760-vs-440 Hz isolation > 40 dB on {backend}, got {side_iso_db:.2f} dB"
            )
            isolations[backend] = (mid_iso_db, side_iso_db)

    return isolations


def main() -> None:
    sweep_diff = test_cpp_vs_rust_automated_cutoff_sweep_parity()
    peak, rms = test_render_engine_timed_chord_and_bounds()
    preset_count = test_preset_loading()
    chain_peak, chain_rms = test_processor_chain_and_properties()
    wav_frames, wav_bytes = test_streaming_wav_writer()
    unison_spreads = test_unison_stereo_rendering_both_backends()
    mpe_diffs = test_mpe_note_expression_both_backends()
    sustain_stats = test_sustain_pedal_and_panic_both_backends()
    fx_stats = test_stereo_fx_engine_both_backends()
    sampler_stats = test_sample_zone_player_both_backends()
    sinc_snrs = test_sinc_resample_wav_both_backends()
    pvoc_freqs = test_pvoc_warp_wav_with_preroll_both_backends()
    aural_stats = test_aural_measure_both_backends()
    stem_iso = test_stem_eq_mid_side_both_backends()

    print("[PASS] Python DSP quality & cross-backend regression suite passed.")
    print(f"       (a) Automated cutoff/drive/Q sweep C++ vs Rust max diff = {sweep_diff:.2e}")
    print(f"       (b) Timed chord RenderEngine finite/bounded (peak={peak:.3f}, rms={rms:.3f})")
    if preset_count > 0:
        print(f"       (c) Verified {preset_count} factory presets in presets/*.json across C++ & Rust")
    else:
        print("       (c) Verified load_preset() via synthetic preset (presets/*.json not yet present)")
    print(f"       (d) ProcessorChain & typed properties verified (peak={chain_peak:.3f}, rms={chain_rms:.3f})")
    print(f"       (e) StreamingWavWriter verified ({wav_frames} frames, {wav_bytes} bytes, RIFF/WAVE OK)")
    print(
        f"       (f) 5-voice stereo unison verified (max|L-R|: rust={unison_spreads['rust']:.3f}, "
        f"cpp={unison_spreads['cpp']:.3f})"
    )
    print(
        f"       (g) MPE per-note expression verified (max_diff: rust={mpe_diffs['rust']:.3f}, "
        f"cpp={mpe_diffs['cpp']:.3f})"
    )
    print(
        f"       (h) CC64 sustain & panic() verified (held_rms: rust={sustain_stats['rust'][0]:.3f}, "
        f"cpp={sustain_stats['cpp'][0]:.3f}; panic_peak <= 1e-7)"
    )
    print(
        f"       (i) StereoFxEngine & 8x8 FDN Reverb verified (latency: rust={fx_stats['rust'][0]}, "
        f"cpp={fx_stats['cpp'][0]}; tail_rms: rust={fx_stats['rust'][2]:.4f}, cpp={fx_stats['cpp'][2]:.4f})"
    )
    print(
        f"       (j) SampleZonePlayer [start,end) slice, choke group & 0% vel gain verified "
        f"(rust={sampler_stats['rust'][0]}f, cpp={sampler_stats['cpp'][0]}f)"
    )
    print(
        f"       (k) dsplab_sinc/v1 44.1k->48k->44.1k WAV SNR verified "
        f"(rust={sinc_snrs['rust']:.2f} dB, cpp={sinc_snrs['cpp']:.2f} dB)"
    )
    print(
        f"       (l) dsplab_pvoc_transient/v1 pre-roll warp 440 Hz pitch preserved "
        f"(rust={pvoc_freqs['rust'][0]:.1f}/{pvoc_freqs['rust'][1]:.1f} Hz, "
        f"cpp={pvoc_freqs['cpp'][0]:.1f}/{pvoc_freqs['cpp'][1]:.1f} Hz)"
    )
    print(
        f"       (m) dsplab_aural_measure/v1 BS.1770-4 & 4x True-Peak verified "
        f"(LUFS: rust={aural_stats['rust'][0]:.3f}, cpp={aural_stats['cpp'][0]:.3f}; "
        f"dBTP: rust=+{aural_stats['rust'][1]:.2f}, cpp=+{aural_stats['cpp'][1]:.2f})"
    )
    print(
        f"       (n) dsplab_stem_eq/v1 Mid-Side zero-phase EQ isolation verified "
        f"(Mid/Side dB: rust={stem_iso['rust'][0]:.1f}/{stem_iso['rust'][1]:.1f}, "
        f"cpp={stem_iso['cpp'][0]:.1f}/{stem_iso['cpp'][1]:.1f})"
    )


if __name__ == "__main__":
    main()
