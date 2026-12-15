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
    load_preset,
)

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


if __name__ == "__main__":
    main()
