from __future__ import annotations

import hashlib
import json
import math
from pathlib import Path
import sys
import tempfile
from typing import Any
import urllib.error
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from dsplab_py import (
    PROFILE_CLASP_WORKBENCH,
    PROFILE_REFERENCE,
    PROFILE_TRANSPORT_E9,
    SCHEMA_CAPABILITIES,
    SCHEMA_CLASP_ERROR,
    SCHEMA_CLASP_LISTENING_REPORT,
    SCHEMA_CLASP_SEAL_RENDER,
    SCHEMA_CLASP_VOICINGS,
    VOICING_PROFILE_IDS,
    ClaspGateway,
    MusicalTransportEngine,
    capabilities_list,
    make_pattern_note,
    start_clasp_workbench,
)


def _check_finite_and_stats(buf_l, buf_r) -> tuple[float, float]:
    """Return `(peak, rms)` while asserting all stereo samples are finite."""
    assert len(buf_l) == len(buf_r), f"Stereo length mismatch: {len(buf_l)} != {len(buf_r)}"
    peak = 0.0
    energy = 0.0
    for l_val, r_val in zip(buf_l, buf_r):
        assert math.isfinite(l_val) and math.isfinite(r_val), (
            f"Non-finite audio sample detected: ({l_val}, {r_val})"
        )
        peak = max(peak, abs(l_val), abs(r_val))
        energy += 0.5 * (l_val * l_val + r_val * r_val)
    rms = math.sqrt(energy / max(1, len(buf_l)))
    return peak, rms


def _dft_tone_amplitude(samples, sr: float, freq_hz: float) -> float:
    """Compute normalized Hann-windowed DFT amplitude at `freq_hz`."""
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


def _http_request(
    url: str,
    *,
    method: str = "GET",
    json_body: dict[str, Any] | None = None,
    headers: dict[str, str] | None = None,
) -> tuple[int, dict[str, str], bytes]:
    req_headers: dict[str, str] = {}
    if headers:
        req_headers.update(headers)
    data_bytes: bytes | None = None
    if json_body is not None:
        data_bytes = json.dumps(json_body).encode("utf-8")
        req_headers.setdefault("Content-Type", "application/json")
    req = urllib.request.Request(url, data=data_bytes, headers=req_headers, method=method)
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    try:
        with opener.open(req, timeout=15.0) as resp:
            hdrs = {k.lower(): v for k, v in resp.headers.items()}
            return int(resp.status), hdrs, resp.read()
    except urllib.error.HTTPError as exc:
        hdrs = {k.lower(): v for k, v in exc.headers.items()}
        body = exc.read()
        exc.close()
        return int(exc.code), hdrs, body


def test_a_gate_e9_rational_clock_drift_and_parity() -> dict[str, Any]:
    """(a) Gate E9: Zero integer rational clock drift + C++ vs. Rust transport audio & state parity."""
    caps = capabilities_list()
    assert caps["schema"] == SCHEMA_CAPABILITIES
    assert caps["wave7_ready"] is True, f"Expected wave7_ready=True, got: {caps}"
    assert PROFILE_TRANSPORT_E9 in caps["profiles"]
    assert PROFILE_CLASP_WORKBENCH in caps["profiles"]
    for b_name in ("rust", "cpp"):
        st = caps["backends"][b_name]
        assert st["available"] and st["wave7_ready"], (
            f"Backend {b_name} missing Wave 7 transport symbols: {st}"
        )

    # 1. Exact 1-hour (172,800,000 frames @ 48 kHz, 120 BPM) zero-drift integer clock proof
    for backend in ("rust", "cpp"):
        with MusicalTransportEngine(sample_rate=48_000.0, max_block_size=512, backend=backend) as tr:
            tr.set_tempo(120.0, 4)
            # Process irregular prime callback blocks totaling 96,000 frames (1 exact bar = 4000 milli_qn)
            rem = 96_000
            prime_sizes = (113, 257, 389, 509)
            step_idx = 0
            while rem > 0:
                blk = min(rem, prime_sizes[step_idx % len(prime_sizes)])
                l_buf, r_buf = tr.process(blk)
                _check_finite_and_stats(l_buf, r_buf)
                rem -= blk
                step_idx += 1

            st_bar1 = tr.get_state()
            assert st_bar1.hardware_frames == 96_000
            assert st_bar1.arrangement_milli_qn == 4000, (
                f"{backend}: expected 4000 milli_qn at frame 96000, got {st_bar1.arrangement_milli_qn}"
            )
            assert st_bar1.current_bar == 1

            # Advance remaining 172,704,000 frames to 1 full hour (172,800,000 frames = 7,200,000 milli_qn)
            remaining_hour = 172_800_000 - 96_000
            chunk = 48_000_000
            while remaining_hour > 0:
                step = min(remaining_hour, chunk)
                tr.notify_overload(step)
                remaining_hour -= step

            st_hour = tr.get_state()
            assert st_hour.hardware_frames == 172_800_000
            assert st_hour.arrangement_milli_qn == 7_200_000, (
                f"{backend}: 1-hour rational clock drifted: got {st_hour.arrangement_milli_qn}, expected 7200000"
            )
            assert st_hour.current_bar == 1800

        # Non-integer BPM (127.3 BPM @ 44.1 kHz) exact rational division check
        with MusicalTransportEngine(sample_rate=44_100.0, max_block_size=512, backend=backend) as tr2:
            tr2.set_tempo(127.3, 4)
            total_f = 0
            for blk in (199, 257, 311, 509, 127, 443, 512, 337):
                tr2.process(blk)
                total_f += blk
            expected_mqn = (total_f * 127_300) // (60 * 44_100)
            st_odd = tr2.get_state()
            assert st_odd.hardware_frames == total_f
            assert st_odd.arrangement_milli_qn == expected_mqn, (
                f"{backend}: 127.3 BPM @ 44.1k mismatch: got {st_odd.arrangement_milli_qn}, expected {expected_mqn}"
            )

    # 2. C++ vs. Rust sample-level audio & state parity across accompaniment + human notes
    pattern_notes = [
        make_pattern_note(0, 420, 48, 0.82),
        make_pattern_note(500, 420, 55, 0.78),
        make_pattern_note(1000, 420, 60, 0.80),
        make_pattern_note(1500, 420, 64, 0.76),
    ]
    outputs: dict[str, tuple[list[float], list[float], dict[str, Any]]] = {}
    for backend in ("rust", "cpp"):
        with MusicalTransportEngine(sample_rate=48_000.0, max_block_size=512, backend=backend) as tr:
            tr.set_tempo(120.0, 4)
            tr.stage_pattern(10, 2000, pattern_notes, quantize_to_bar=False)
            acc_l: list[float] = []
            acc_r: list[float] = []
            for idx, blk in enumerate((257, 313, 199, 401, 509, 257, 389, 275)):
                if idx == 2:
                    tr.human_note_on(72, 0.80)
                elif idx == 6:
                    tr.human_note_off(72)
                bl, br = tr.process(blk)
                acc_l.extend(bl)
                acc_r.extend(br)
            outputs[backend] = (acc_l, acc_r, tr.get_state().to_dict())

    rust_l, rust_r, rust_st = outputs["rust"]
    cpp_l, cpp_r, cpp_st = outputs["cpp"]
    assert rust_st == cpp_st, f"C++ vs Rust transport state diverged: rust={rust_st}, cpp={cpp_st}"
    _, rms_r = _check_finite_and_stats(rust_l, rust_r)
    _, rms_c = _check_finite_and_stats(cpp_l, cpp_r)
    assert rms_r > 0.015 and rms_c > 0.015

    max_diff = max(
        max(abs(a - b) for a, b in zip(rust_l, cpp_l)),
        max(abs(a - b) for a, b in zip(rust_r, cpp_r)),
    )
    assert max_diff < 1e-4, f"Gate E9 C++ vs Rust transport audio parity diverged: {max_diff:.3e}"
    return {"max_parity_diff": max_diff, "hour_milli_qn": 7_200_000}


def test_b_gate_e9_mid_block_bar_quantized_handoff() -> dict[str, Any]:
    """(b) Gate E9: Pattern 1 -> Pattern 2 switches at exact bar boundary frame 96,000 in 257-frame blocks."""
    sr = 48_000.0
    prime_block = 257
    bar_boundary_frame = 96_000  # 4 beats @ 120 BPM, 48 kHz

    pat1 = [
        make_pattern_note(0, 900, 48, 0.85),      # C3 = 130.81 Hz
        make_pattern_note(1000, 900, 48, 0.85),
        make_pattern_note(2000, 900, 48, 0.85),
        make_pattern_note(3000, 900, 48, 0.85),
    ]
    pat2 = [
        make_pattern_note(0, 900, 81, 0.85),      # A5 = 880.0 Hz
        make_pattern_note(1000, 900, 81, 0.85),
        make_pattern_note(2000, 900, 81, 0.85),
        make_pattern_note(3000, 900, 81, 0.85),
    ]

    first_diverge_by_backend: dict[str, int] = {}
    ratios_by_backend: dict[str, float] = {}

    for backend in ("rust", "cpp"):
        with (
            MusicalTransportEngine(sample_rate=sr, max_block_size=512, backend=backend) as tr_handoff,
            MusicalTransportEngine(sample_rate=sr, max_block_size=512, backend=backend) as tr_ctrl,
        ):
            for tr in (tr_handoff, tr_ctrl):
                tr.set_tempo(120.0, 4)
                tr.stage_pattern(1, 4000, pat1, quantize_to_bar=False)

            handoff_l: list[float] = []
            ctrl_l: list[float] = []
            total_blocks = 440  # 440 * 257 = 113,080 frames (> 96,000)

            for b_idx in range(total_blocks):
                if b_idx == 40:  # frame 10,280 (well inside Bar 0)
                    tr_handoff.stage_pattern(2, 4000, pat2, quantize_to_bar=True)
                    st_staged = tr_handoff.get_state()
                    assert st_staged.active_pattern_id == 1
                    assert st_staged.pending_pattern_id == 2

                hl, hr = tr_handoff.process(prime_block)
                cl, _ = tr_ctrl.process(prime_block)
                _check_finite_and_stats(hl, hr)
                handoff_l.extend(hl)
                ctrl_l.extend(cl)

                end_frame = (b_idx + 1) * prime_block
                st_now = tr_handoff.get_state()
                if end_frame < bar_boundary_frame:
                    assert st_now.current_bar == 0
                    assert st_now.active_pattern_id == 1, (
                        f"{backend}: premature pattern switch at frame {end_frame}"
                    )
                    assert (b_idx < 40) or (st_now.pending_pattern_id == 2)
                elif end_frame - prime_block < bar_boundary_frame <= end_frame:
                    # Exact prime block [95,861, 96,118) spanning frame 96,000!
                    assert st_now.current_bar == 1
                    assert st_now.active_pattern_id == 2, (
                        f"{backend}: expected pattern 2 active after spanning frame 96000, got {st_now.to_dict()}"
                    )
                    assert st_now.pending_pattern_id == 0

            # Sample-accurate proof: every sample [0, 96_000) must match control (0 diff),
            # and divergence must start at exact frame 96,000!
            pre_boundary_max_diff = max(
                abs(handoff_l[i] - ctrl_l[i]) for i in range(bar_boundary_frame)
            )
            assert pre_boundary_max_diff == 0.0, (
                f"{backend}: audio changed prior to bar boundary frame 96000 (max_diff={pre_boundary_max_diff:.3e})"
            )

            first_diverge = None
            for i in range(bar_boundary_frame, bar_boundary_frame + 64):
                if abs(handoff_l[i] - ctrl_l[i]) > 1e-7:
                    first_diverge = i
                    break
            assert first_diverge is not None and bar_boundary_frame <= first_diverge <= bar_boundary_frame + 2, (
                f"{backend}: expected pattern 2 onset right at frame 96000, got first_diverge={first_diverge}"
            )
            first_diverge_by_backend[backend] = int(first_diverge)

            # Spectral proof: 880 Hz (A5) dominates after frame 96,000 vs before frame 96,000
            amp_880_pre = _dft_tone_amplitude(handoff_l[72_500:90_000], sr, 880.0)
            amp_880_post = _dft_tone_amplitude(handoff_l[96_200:112_500], sr, 880.0)
            ratio = amp_880_post / max(1e-9, amp_880_pre)
            assert amp_880_post > 0.015 and ratio > 8.0, (
                f"{backend}: expected strong 880 Hz A5 onset after bar handoff (pre={amp_880_pre:.4e}, post={amp_880_post:.4e})"
            )
            ratios_by_backend[backend] = ratio

    return {
        "first_diverge_frame": first_diverge_by_backend,
        "a5_gain_ratio": ratios_by_backend,
    }


def test_c_gate_e9_live_human_takeover() -> dict[str, Any]:
    """(c) Gate E9: set_human_takeover(True) silences ch-1 accompaniment while keeping ch-0 human audible."""
    sr = 48_000.0
    # Dense eighth-note C3 (130.8128 Hz) accompaniment on channel 1
    accompaniment = [
        make_pattern_note(step * 500, 420, 48, 0.85)
        for step in range(8)
    ]
    c3_hz = 440.0 * (2.0 ** ((48 - 69) / 12.0))   # 130.8128 Hz
    fs5_hz = 440.0 * (2.0 ** ((78 - 69) / 12.0))  # 739.9888 Hz (inharmonic with C3!)

    suppression_db: dict[str, float] = {}
    for backend in ("rust", "cpp"):
        with (
            MusicalTransportEngine(sample_rate=sr, max_block_size=512, backend=backend) as tr,
            MusicalTransportEngine(sample_rate=sr, max_block_size=512, backend=backend) as ctrl_human,
        ):
            tr.set_tempo(120.0, 4)
            ctrl_human.set_tempo(120.0, 4)
            tr.stage_pattern(1, 4000, accompaniment, quantize_to_bar=False)
            tr.human_note_on(78, 0.85)  # Live human F#5 on channel 0
            ctrl_human.human_note_on(78, 0.85)

            # 1. Both accompaniment (ch 1) and human (ch 0) active
            both_l, both_r = tr.process(16_000)
            ctrl_human.process(16_000)
            _check_finite_and_stats(both_l, both_r)
            c3_before = _dft_tone_amplitude(both_l[2_000:15_000], sr, c3_hz)
            fs5_before = _dft_tone_amplitude(both_l[2_000:15_000], sr, fs5_hz)
            assert c3_before > 0.015 and fs5_before > 0.015, (
                f"{backend}: expected both accompaniment & human audible before takeover "
                f"(c3={c3_before:.4f}, fs5={fs5_before:.4f})"
            )

            # 2. Activate live human takeover -> releases ch-1 and suppresses new ch-1 notes
            tr.set_human_takeover(True)
            assert tr.get_state().human_takeover_active == 1

            # Advance 96,000 frames (2.0 s = 8 eighth-note slots) so ch-1 ADSR + 0.28s delay tail decay
            decay_l, decay_r = tr.process(96_000)
            ctrl_human.process(96_000)
            _check_finite_and_stats(decay_l, decay_r)

            # Render another 24,000 frames (spanning 2 accompaniment eighth-note slots!)
            takeover_l, takeover_r = tr.process(24_000)
            human_only_l, _ = ctrl_human.process(24_000)
            _, takeover_rms = _check_finite_and_stats(takeover_l, takeover_r)
            c3_after = _dft_tone_amplitude(takeover_l, sr, c3_hz)
            fs5_after = _dft_tone_amplitude(takeover_l, sr, fs5_hz)
            vs_human_diff = max(abs(a - b) for a, b in zip(takeover_l, human_only_l))

            assert takeover_rms > 0.02 and fs5_after > 0.015, (
                f"{backend}: channel-0 human note was interrupted during takeover "
                f"(rms={takeover_rms:.4f}, fs5={fs5_after:.4f})"
            )
            assert vs_human_diff < 5e-4 and c3_after < 2e-3, (
                f"{backend}: channel-1 accompaniment failed to silence under human takeover "
                f"(vs_human_diff={vs_human_diff:.4e}, c3_after={c3_after:.4e})"
            )
            suppression_db[backend] = 20.0 * math.log10(c3_before / max(1e-12, vs_human_diff))

            # 3. Release takeover and verify accompaniment resumes cleanly on next trigger
            tr.set_human_takeover(False)
            assert tr.get_state().human_takeover_active == 0
            tr.human_note_off(78)
            resume_l, resume_r = tr.process(24_000)
            _check_finite_and_stats(resume_l, resume_r)
            c3_resumed = _dft_tone_amplitude(resume_l[12_000:], sr, c3_hz)
            assert c3_resumed > 0.012, (
                f"{backend}: expected accompaniment to resume after set_human_takeover(False)"
            )

    return {"accompaniment_suppression_db": suppression_db}


def test_d_gate_e9_overload_recovery_and_panic() -> dict[str, Any]:
    """(d) Gate E9: notify_overload(1024) preserves bar phase & click-free recovery; panic() zeroes output."""
    sr = 48_000.0
    pat = [
        make_pattern_note(0, 900, 52, 0.82),
        make_pattern_note(1000, 900, 55, 0.82),
        make_pattern_note(2000, 900, 59, 0.82),
        make_pattern_note(3000, 900, 64, 0.82),
    ]
    post_panic_peaks: dict[str, float] = {}

    for backend in ("rust", "cpp"):
        with MusicalTransportEngine(sample_rate=sr, max_block_size=512, backend=backend) as tr:
            tr.set_tempo(120.0, 4)  # 96,000 frames per bar
            tr.stage_pattern(7, 4000, pat, quantize_to_bar=False)
            tr.human_note_on(67, 0.85)

            pre_l, pre_r = tr.process(12_000)
            _, pre_rms = _check_finite_and_stats(pre_l, pre_r)
            assert pre_rms > 0.02

            # Inject synthetic 1024-frame callback XRUN
            tr.notify_overload(1024)
            st_xrun = tr.get_state()
            assert st_xrun.overload_recoveries == 1
            assert st_xrun.hardware_frames == 13_024
            assert st_xrun.arrangement_milli_qn == (13_024 * 120_000) // (60 * 48_000)

            # Verify click-free finite recovery callback
            rec_l, rec_r = tr.process(512)
            rec_peak, _ = _check_finite_and_stats(rec_l, rec_r)
            assert rec_peak < 1.5, f"{backend}: unexpected transient spike after overload ({rec_peak:.3f})"
            max_step = max(
                max(abs(rec_l[i] - rec_l[i - 1]) for i in range(1, len(rec_l))),
                max(abs(rec_r[i] - rec_r[i - 1]) for i in range(1, len(rec_r))),
            )
            assert max_step < 0.35, f"{backend}: discontinuity step detected on XRUN recovery ({max_step:.3f})"

            # Advance exact remaining frames to bar boundary 96,000 -> bar phase must have 0 drift!
            rem_to_bar = 96_000 - (13_024 + 512)
            bar_l, bar_r = tr.process(rem_to_bar)
            _check_finite_and_stats(bar_l, bar_r)

            st_bar = tr.get_state()
            assert st_bar.hardware_frames == 96_000
            assert st_bar.arrangement_milli_qn == 4000, (
                f"{backend}: bar phase drifted across XRUN: got {st_bar.arrangement_milli_qn}, expected 4000"
            )
            assert st_bar.current_bar == 1
            assert st_bar.overload_recoveries == 1

            # Trigger active voices, then assert panic() zeroes output immediately
            tr.human_note_on(60, 0.9)
            tr.human_note_on(64, 0.9)
            act_l, act_r = tr.process(512)
            _, act_rms = _check_finite_and_stats(act_l, act_r)
            assert act_rms > 0.02

            tr.panic()
            zero_l, zero_r = tr.process(256)
            panic_peak, _ = _check_finite_and_stats(zero_l, zero_r)
            assert panic_peak <= 1e-7, f"{backend}: expected hard silence after panic(), got {panic_peak:.3e}"
            post_panic_peaks[backend] = panic_peak

    return {"post_panic_peaks": post_panic_peaks}


def test_e_clasp_voicings_and_idempotency() -> dict[str, Any]:
    """(e) Clasp propose_voicings: baseline + 4 profiles, geometric metrics & request_id idempotency."""
    progression = ["Dm9", "G13", "Cmaj9", "A7alt"]
    with tempfile.TemporaryDirectory() as tmp:
        gw = ClaspGateway(tmp)

        res1 = gw.propose_voicings("voicing-req-001", progression, backend="rust")
        assert res1["schema"] == SCHEMA_CLASP_VOICINGS
        assert res1["ok"] is True
        assert res1["replayed"] is False
        assert res1["ranked"] is False
        assert res1["preference_claim"] == "none"
        assert res1["human_listening"] == "not_performed"
        assert res1["candidate_ids"] == list(VOICING_PROFILE_IDS)
        assert len(res1["candidates"]) == 5

        base_cand = res1["candidates_by_id"]["no_addition"]
        rootless_cand = res1["candidates_by_id"]["rootless_type_a_b"]
        assert base_cand["is_baseline"] is True

        for cid in VOICING_PROFILE_IDS:
            c = res1["candidates_by_id"][cid]
            m = c["metrics"]
            assert isinstance(m["total_semitone_motion"], int) and m["total_semitone_motion"] >= 0
            assert isinstance(m["common_tones"], int) and m["common_tones"] >= 0
            assert isinstance(m["register_span_semis"], int) and m["register_span_semis"] > 0
            assert len(c["chords"]) == 4
            assert len(c["notes"]) >= 12

        assert rootless_cand["metrics"]["total_semitone_motion"] < base_cand["metrics"]["total_semitone_motion"]

        # Identical (endpoint, request_id, payload) replays exact stored receipt with replayed=True
        res_replay = gw.propose_voicings("voicing-req-001", progression, backend="rust")
        assert res_replay["schema"] == SCHEMA_CLASP_VOICINGS
        assert res_replay["replayed"] is True
        assert res_replay["candidates"] == res1["candidates"]

        # Same request_id with mutated progression payload -> structured idempotency_conflict
        res_conflict = gw.propose_voicings("voicing-req-001", ["Fm9", "Bb13", "Ebmaj9"], backend="rust")
        assert res_conflict["schema"] == SCHEMA_CLASP_ERROR
        assert res_conflict["ok"] is False
        assert res_conflict["code"] == "idempotency_conflict"

        return {
            "baseline_motion": base_cand["metrics"]["total_semitone_motion"],
            "rootless_motion": rootless_cand["metrics"]["total_semitone_motion"],
        }


def test_f_clasp_mandatory_render_seal_gate() -> dict[str, Any]:
    """(f) Mandatory render-seal gate refuses unsealed/agent/unconfirmed/bad-span reports, seals valid human report."""
    with tempfile.TemporaryDirectory() as tmp:
        gw = ClaspGateway(tmp)
        voicings = gw.propose_voicings("v-01", ["Dm9", "G13", "Cmaj9", "A7alt"], backend="rust")
        cand = voicings["candidates_by_id"]["rootless_type_a_b"]

        # 1. Unsealed SHA-256 -> refused with code="unsealed_render"
        err_unsealed = gw.submit_listening_report(
            request_id="rep-unsealed",
            render_sha256="a" * 64,
            actor="Alice",
            actor_kind="human",
            confirmed_listened=True,
            start_frame=0,
            end_frame=48_000,
            decision="keep",
            note="Live WASM sounded nice",
        )
        assert err_unsealed["schema"] == SCHEMA_CLASP_ERROR
        assert err_unsealed["code"] == "unsealed_render"

        # 2. Seal deterministic offline render (and verify idempotent replay + conflict)
        sealed = gw.seal_render(
            request_id="seal-01",
            candidate_id=cand["candidate_id"],
            notes=cand["notes"],
            body_beats=8.0,
            tail_sec=1.0,
            backend="rust",
        )
        assert sealed["schema"] == SCHEMA_CLASP_SEAL_RENDER
        assert sealed["profile"] == PROFILE_REFERENCE
        assert sealed["replayed"] is False
        assert sealed["human_listening"] == "not_performed"
        assert sealed["measurement"]["evidence_kind"] == "measurement"
        wav_path = Path(sealed["output_path"])
        assert wav_path.is_file()
        assert hashlib.sha256(wav_path.read_bytes()).hexdigest() == sealed["output_sha256"]

        sealed_replay = gw.seal_render(
            request_id="seal-01",
            candidate_id=cand["candidate_id"],
            notes=cand["notes"],
            body_beats=8.0,
            tail_sec=1.0,
            backend="rust",
        )
        assert sealed_replay["replayed"] is True
        assert sealed_replay["output_sha256"] == sealed["output_sha256"]

        sha = sealed["output_sha256"]
        total_frames = sealed["total_frames"]

        # 3. Non-human actor_kind="agent" & blank actor -> refused with code="invalid_attribution"
        err_agent = gw.submit_listening_report(
            request_id="rep-agent",
            render_sha256=sha,
            actor="verifier-bot",
            actor_kind="agent",
            confirmed_listened=True,
            start_frame=0,
            end_frame=total_frames,
            decision="keep",
            note="Automated check",
        )
        assert err_agent["schema"] == SCHEMA_CLASP_ERROR
        assert err_agent["code"] == "invalid_attribution"

        err_blank_actor = gw.submit_listening_report(
            request_id="rep-blank-actor",
            render_sha256=sha,
            actor="   ",
            actor_kind="human",
            confirmed_listened=True,
            start_frame=0,
            end_frame=total_frames,
            decision="keep",
            note="Missing name",
        )
        assert err_blank_actor["schema"] == SCHEMA_CLASP_ERROR
        assert err_blank_actor["code"] == "invalid_attribution"

        # 4. Unconfirmed listening (confirmed_listened=False) -> refused with code="unconfirmed_listening"
        err_unconf = gw.submit_listening_report(
            request_id="rep-unconf",
            render_sha256=sha,
            actor="Alice",
            actor_kind="human",
            confirmed_listened=False,
            start_frame=0,
            end_frame=total_frames,
            decision="keep",
            note="Did not tick confirmation",
        )
        assert err_unconf["schema"] == SCHEMA_CLASP_ERROR
        assert err_unconf["code"] == "unconfirmed_listening"

        # 5. Out-of-bounds [start_frame, end_frame) -> refused with code="invalid_frame_interval"
        for idx, (s_f, e_f) in enumerate(((-1, 100), (1000, 1000), (2000, 1000), (0, total_frames + 1))):
            err_span = gw.submit_listening_report(
                request_id=f"rep-badspan-{idx}",
                render_sha256=sha,
                actor="Alice",
                actor_kind="human",
                confirmed_listened=True,
                start_frame=s_f,
                end_frame=e_f,
                decision="keep",
                note="Bad interval",
            )
            assert err_span["schema"] == SCHEMA_CLASP_ERROR
            assert err_span["code"] == "invalid_frame_interval"

        # 6. Valid human listening report -> persisted & SHA-256 verified!
        valid_rep = gw.submit_listening_report(
            request_id="rep-human-ok",
            render_sha256=sha,
            actor="Alice Listener",
            actor_kind="human",
            confirmed_listened=True,
            start_frame=0,
            end_frame=total_frames,
            decision="keep",
            note="Smooth guide-tone voice leading from Dm9 into G13.",
        )
        assert valid_rep["schema"] == SCHEMA_CLASP_LISTENING_REPORT
        assert valid_rep["ok"] is True
        assert valid_rep["evidence_kind"] == "listener"
        assert valid_rep["actor_kind"] == "human"
        assert valid_rep["render_sha256"] == sha
        assert valid_rep["replayed"] is False

        rep_file = Path(valid_rep["report_path"])
        assert rep_file.is_file()
        assert hashlib.sha256(rep_file.read_bytes()).hexdigest() == valid_rep["report_sha256"]

        rep_replay = gw.submit_listening_report(
            request_id="rep-human-ok",
            render_sha256=sha,
            actor="Alice Listener",
            actor_kind="human",
            confirmed_listened=True,
            start_frame=0,
            end_frame=total_frames,
            decision="keep",
            note="Smooth guide-tone voice leading from Dm9 into G13.",
        )
        assert rep_replay["replayed"] is True
        assert rep_replay["report_sha256"] == valid_rep["report_sha256"]

        return {
            "sealed_sha256": sha[:12],
            "report_sha256": valid_rep["report_sha256"][:12],
            "total_frames": total_frames,
        }


def test_g_clasp_loopback_http_workbench_roundtrip() -> dict[str, Any]:
    """(g) Loopback 127.0.0.1 HTTP micro-app: COOP/COEP headers, foreign Origin 403, full round-trip."""
    with tempfile.TemporaryDirectory() as tmp:
        with start_clasp_workbench(tmp, port=0) as wb:
            assert wb.host == "127.0.0.1"
            assert wb.port > 0
            base = wb.base_url

            # 1. GET / serves micro-app HTML with COOP/COEP cross-origin isolation headers
            status_idx, hdrs_idx, html_bytes = _http_request(f"{base}/")
            assert status_idx == 200
            assert hdrs_idx.get("cross-origin-opener-policy") == "same-origin"
            assert hdrs_idx.get("cross-origin-embedder-policy") == "require-corp"
            html_text = html_bytes.decode("utf-8")
            assert "CLASP VOICING" in html_text
            assert "Ephemeral Live WASM Preview" in html_text

            # Also verify /web-demo/worklet.js static asset serves cleanly with COOP/COEP
            status_wk, hdrs_wk, wk_bytes = _http_request(f"{base}/web-demo/worklet.js")
            assert status_wk == 200
            assert hdrs_wk.get("cross-origin-embedder-policy") == "require-corp"
            assert b"AudioWorkletProcessor" in wk_bytes

            # 2. Spoofed foreign Origin header MUST be rejected with 403 Forbidden
            status_evil, hdrs_evil, evil_bytes = _http_request(
                f"{base}/api/clasp/voicings",
                method="POST",
                json_body={"request_id": "evil-1", "progression": ["Cmaj9"]},
                headers={"Origin": "https://evil.example"},
            )
            assert status_evil == 403, f"Expected 403 for foreign Origin, got {status_evil}"
            assert hdrs_evil.get("cross-origin-opener-policy") == "same-origin"
            evil_err = json.loads(evil_bytes.decode("utf-8"))
            assert evil_err["schema"] == SCHEMA_CLASP_ERROR
            assert evil_err["code"] == "forbidden_origin"

            # 3. Full loopback HTTP round-trip: capabilities -> voicings -> seal-render -> WAV -> listening-report
            loopback_headers = {"Origin": base}

            st_cap, _, cap_bytes = _http_request(
                f"{base}/api/clasp/capabilities", headers=loopback_headers
            )
            assert st_cap == 200
            cap_json = json.loads(cap_bytes.decode("utf-8"))
            assert cap_json["schema"] == SCHEMA_CAPABILITIES

            st_v, _, v_bytes = _http_request(
                f"{base}/api/clasp/voicings",
                method="POST",
                json_body={
                    "request_id": "http-voicings-1",
                    "progression": ["Dm9", "G13", "Cmaj9", "A7alt"],
                    "backend": "cpp",
                },
                headers=loopback_headers,
            )
            assert st_v == 200
            v_json = json.loads(v_bytes.decode("utf-8"))
            assert v_json["schema"] == SCHEMA_CLASP_VOICINGS
            chosen = v_json["candidates_by_id"]["shell_3_7_plus_bass"]

            st_seal, _, seal_bytes = _http_request(
                f"{base}/api/clasp/seal-render",
                method="POST",
                json_body={
                    "request_id": "http-seal-1",
                    "candidate_id": chosen["candidate_id"],
                    "notes": chosen["notes"],
                    "body_beats": 8.0,
                    "tail_sec": 0.5,
                    "backend": "cpp",
                },
                headers=loopback_headers,
            )
            assert st_seal == 200
            seal_json = json.loads(seal_bytes.decode("utf-8"))
            assert seal_json["schema"] == SCHEMA_CLASP_SEAL_RENDER

            # Fetch the sealed WAV over HTTP (/renders/<filename>.wav) and verify exact byte SHA-256!
            st_wav, hdrs_wav, wav_http_bytes = _http_request(
                f"{base}{seal_json['render_url']}",
                headers=loopback_headers,
            )
            assert st_wav == 200
            assert "audio/wav" in hdrs_wav.get("content-type", "")
            assert hashlib.sha256(wav_http_bytes).hexdigest() == seal_json["output_sha256"]

            # Submit attributed human listening report over HTTP
            st_rep, _, rep_bytes = _http_request(
                f"{base}/api/clasp/listening-report",
                method="POST",
                json_body={
                    "request_id": "http-report-1",
                    "render_sha256": seal_json["output_sha256"],
                    "actor": "HTTP Listener",
                    "actor_kind": "human",
                    "confirmed_listened": True,
                    "start_frame": 0,
                    "end_frame": seal_json["total_frames"],
                    "decision": "keep",
                    "note": "Verified exact sealed WAV over loopback HTTP.",
                },
                headers=loopback_headers,
            )
            assert st_rep == 200
            rep_json = json.loads(rep_bytes.decode("utf-8"))
            assert rep_json["schema"] == SCHEMA_CLASP_LISTENING_REPORT
            assert len(rep_json["report_sha256"]) == 64

            return {
                "port": wb.port,
                "wav_bytes": len(wav_http_bytes),
                "report_sha256": rep_json["report_sha256"][:12],
            }


def main() -> None:
    a = test_a_gate_e9_rational_clock_drift_and_parity()
    b = test_b_gate_e9_mid_block_bar_quantized_handoff()
    c = test_c_gate_e9_live_human_takeover()
    d = test_d_gate_e9_overload_recovery_and_panic()
    e = test_e_clasp_voicings_and_idempotency()
    f = test_f_clasp_mandatory_render_seal_gate()
    g = test_g_clasp_loopback_http_workbench_roundtrip()

    print("[PASS] Wave 7 Gate E9 Transport & Clasp Loopback Workbench Suite (a)-(g) passed.")
    print(
        f"       (a) Gate E9 1-hour rational clock 0 drift ({a['hour_milli_qn']} milli_qn), "
        f"C++/Rust parity diff={a['max_parity_diff']:.2e}"
    )
    print(
        f"       (b) Mid-block 257f bar-quantized handoff at frame {b['first_diverge_frame']} "
        f"(A5 ratio rust={b['a5_gain_ratio']['rust']:.1f}x, cpp={b['a5_gain_ratio']['cpp']:.1f}x)"
    )
    print(
        f"       (c) Live human takeover ch-1 suppression "
        f"(rust={c['accompaniment_suppression_db']['rust']:.1f} dB, "
        f"cpp={c['accompaniment_suppression_db']['cpp']:.1f} dB)"
    )
    print(
        f"       (d) Fault-injected 1024f XRUN bar-phase recovery & panic() silence "
        f"(peak rust={d['post_panic_peaks']['rust']:.2e}, cpp={d['post_panic_peaks']['cpp']:.2e})"
    )
    print(
        f"       (e) Clasp propose_voicings baseline+4 profiles & idempotency "
        f"(motion baseline={e['baseline_motion']} st -> rootless={e['rootless_motion']} st)"
    )
    print(
        f"       (f) Mandatory dsplab_reference/v1 render-seal gate verified "
        f"(wav={f['sealed_sha256']}..., report={f['report_sha256']}...)"
    )
    print(
        f"       (g) Loopback 127.0.0.1:{g['port']} COOP/COEP, foreign Origin 403 & HTTP round-trip "
        f"({g['wav_bytes']} WAV bytes, report={g['report_sha256']}...)"
    )


if __name__ == "__main__":
    main()
