from __future__ import annotations

import json
import math
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from dsplab_py import ParamId, PolySynthEngine, RenderEngine, load_preset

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


def main() -> None:
    sweep_diff = test_cpp_vs_rust_automated_cutoff_sweep_parity()
    peak, rms = test_render_engine_timed_chord_and_bounds()
    preset_count = test_preset_loading()

    print("[PASS] Python DSP quality & cross-backend regression suite passed.")
    print(f"       (a) Automated cutoff/drive/Q sweep C++ vs Rust max diff = {sweep_diff:.2e}")
    print(f"       (b) Timed chord RenderEngine finite/bounded (peak={peak:.3f}, rms={rms:.3f})")
    if preset_count > 0:
        print(f"       (c) Verified {preset_count} factory presets in presets/*.json across C++ & Rust")
    else:
        print("       (c) Verified load_preset() via synthetic preset (presets/*.json not yet present)")


if __name__ == "__main__":
    main()
