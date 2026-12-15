/// Total number of `PolySynth` parameters exposed across the C ABI (`0..=18`).
pub const PARAM_COUNT: u32 = 19;

pub const PARAM_WAVEFORM: u32 = 0;
pub const PARAM_CUTOFF_HZ: u32 = 1;
pub const PARAM_RESONANCE_Q: u32 = 2;
pub const PARAM_ATTACK_SEC: u32 = 3;
pub const PARAM_DECAY_SEC: u32 = 4;
pub const PARAM_SUSTAIN_LEVEL: u32 = 5;
pub const PARAM_RELEASE_SEC: u32 = 6;
pub const PARAM_DELAY_TIME_SEC: u32 = 7;
pub const PARAM_DELAY_FEEDBACK: u32 = 8;
pub const PARAM_DELAY_MIX: u32 = 9;
pub const PARAM_MASTER_GAIN: u32 = 10;
pub const PARAM_FILTER_ENV_AMT: u32 = 11;
pub const PARAM_LFO_RATE_HZ: u32 = 12;
pub const PARAM_LFO_DEPTH: u32 = 13;
pub const PARAM_DRIVE: u32 = 14;
pub const PARAM_FILTER_TYPE: u32 = 15;
pub const PARAM_UNISON_VOICES: u32 = 16;
pub const PARAM_UNISON_DETUNE_CENTS: u32 = 17;
pub const PARAM_PITCH_BEND_RANGE_SEMIS: u32 = 18;

#[inline]
fn lin_to_phys(n: f32, lo: f32, hi: f32) -> f32 {
    lo + n * (hi - lo)
}

#[inline]
fn phys_to_lin(p: f32, lo: f32, hi: f32) -> f32 {
    let clamped = if p.is_nan() { lo } else { p.clamp(lo, hi) };
    (clamped - lo) / (hi - lo)
}

/// Closed-form normalized `[0.0, 1.0]` -> physical unit transfer function (`Gate E3`).
/// Zero allocations, deterministic across C++ and Rust backends.
#[inline]
pub fn param_norm_to_phys(param_id: u32, norm: f32) -> f32 {
    let n = if norm.is_nan() {
        0.0
    } else {
        norm.clamp(0.0, 1.0)
    };
    match param_id {
        PARAM_WAVEFORM => (n * 2.0).round(),
        PARAM_CUTOFF_HZ => 20.0 * 900.0_f32.powf(n),
        PARAM_RESONANCE_Q => lin_to_phys(n, 0.5, 12.0),
        PARAM_ATTACK_SEC => lin_to_phys(n, 0.001, 2.0),
        PARAM_DECAY_SEC => lin_to_phys(n, 0.001, 3.0),
        PARAM_SUSTAIN_LEVEL => lin_to_phys(n, 0.0, 1.0),
        PARAM_RELEASE_SEC => lin_to_phys(n, 0.002, 4.0),
        PARAM_DELAY_TIME_SEC => lin_to_phys(n, 0.01, 1.5),
        PARAM_DELAY_FEEDBACK => lin_to_phys(n, 0.0, 0.92),
        PARAM_DELAY_MIX => lin_to_phys(n, 0.0, 1.0),
        PARAM_MASTER_GAIN => lin_to_phys(n, 0.0, 1.5),
        PARAM_FILTER_ENV_AMT => lin_to_phys(n, -1.0, 1.0),
        PARAM_LFO_RATE_HZ => 0.05 * 500.0_f32.powf(n),
        PARAM_LFO_DEPTH => lin_to_phys(n, 0.0, 1.0),
        PARAM_DRIVE => lin_to_phys(n, 1.0, 8.0),
        PARAM_FILTER_TYPE => n.round(),
        PARAM_UNISON_VOICES => 1.0 + (n * 6.0).round(),
        PARAM_UNISON_DETUNE_CENTS => lin_to_phys(n, 0.0, 50.0),
        PARAM_PITCH_BEND_RANGE_SEMIS => lin_to_phys(n, 1.0, 48.0),
        _ => 0.0,
    }
}

/// Closed-form physical unit -> normalized `[0.0, 1.0]` inverse transfer function (`Gate E3`).
/// Zero allocations, deterministic across C++ and Rust backends.
#[inline]
pub fn param_phys_to_norm(param_id: u32, phys: f32) -> f32 {
    let p = if phys.is_nan() { 0.0 } else { phys };
    match param_id {
        PARAM_WAVEFORM => p.clamp(0.0, 2.0) / 2.0,
        PARAM_CUTOFF_HZ => (p.clamp(20.0, 18_000.0) / 20.0).ln() / 900.0_f32.ln(),
        PARAM_RESONANCE_Q => phys_to_lin(p, 0.5, 12.0),
        PARAM_ATTACK_SEC => phys_to_lin(p, 0.001, 2.0),
        PARAM_DECAY_SEC => phys_to_lin(p, 0.001, 3.0),
        PARAM_SUSTAIN_LEVEL => phys_to_lin(p, 0.0, 1.0),
        PARAM_RELEASE_SEC => phys_to_lin(p, 0.002, 4.0),
        PARAM_DELAY_TIME_SEC => phys_to_lin(p, 0.01, 1.5),
        PARAM_DELAY_FEEDBACK => phys_to_lin(p, 0.0, 0.92),
        PARAM_DELAY_MIX => phys_to_lin(p, 0.0, 1.0),
        PARAM_MASTER_GAIN => phys_to_lin(p, 0.0, 1.5),
        PARAM_FILTER_ENV_AMT => phys_to_lin(p, -1.0, 1.0),
        PARAM_LFO_RATE_HZ => (p.clamp(0.05, 25.0) / 0.05).ln() / 500.0_f32.ln(),
        PARAM_LFO_DEPTH => phys_to_lin(p, 0.0, 1.0),
        PARAM_DRIVE => phys_to_lin(p, 1.0, 8.0),
        PARAM_FILTER_TYPE => p.clamp(0.0, 1.0),
        PARAM_UNISON_VOICES => (p.clamp(1.0, 7.0) - 1.0) / 6.0,
        PARAM_UNISON_DETUNE_CENTS => phys_to_lin(p, 0.0, 50.0),
        PARAM_PITCH_BEND_RANGE_SEMIS => phys_to_lin(p, 1.0, 48.0),
        _ => 0.0,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn e3_all_19_params_closed_form_roundtrip_and_endpoints() {
        for pid in 0..PARAM_COUNT {
            let p0 = param_norm_to_phys(pid, 0.0);
            let p1 = param_norm_to_phys(pid, 1.0);
            assert!(p0.is_finite() && p1.is_finite() && p1 > p0, "pid={pid} p0={p0} p1={p1}");
            assert!((param_phys_to_norm(pid, p0) - 0.0).abs() < 1e-6, "pid={pid}");
            assert!((param_phys_to_norm(pid, p1) - 1.0).abs() < 1e-6, "pid={pid}");

            // Out-of-bounds clamping
            assert_eq!(param_norm_to_phys(pid, -0.5).to_bits(), p0.to_bits());
            assert_eq!(param_norm_to_phys(pid, 1.5).to_bits(), p1.to_bits());

            match pid {
                PARAM_WAVEFORM => {
                    for step in [0.0_f32, 0.5, 1.0] {
                        let phys = param_norm_to_phys(pid, step);
                        let rt = param_phys_to_norm(pid, phys);
                        assert!((rt - step).abs() < 1e-6);
                    }
                }
                PARAM_FILTER_TYPE => {
                    for step in [0.0_f32, 1.0] {
                        let phys = param_norm_to_phys(pid, step);
                        let rt = param_phys_to_norm(pid, phys);
                        assert!((rt - step).abs() < 1e-6);
                    }
                }
                PARAM_UNISON_VOICES => {
                    for k in 0..=6 {
                        let step = k as f32 / 6.0;
                        let phys = param_norm_to_phys(pid, step);
                        assert_eq!(phys, 1.0 + k as f32);
                        let rt = param_phys_to_norm(pid, phys);
                        assert!((rt - step).abs() < 1e-6);
                    }
                }
                _ => {
                    let mut prev = p0;
                    for i in 1..=100 {
                        let n = i as f32 / 100.0;
                        let phys = param_norm_to_phys(pid, n);
                        assert!(phys >= prev, "non-monotonic pid={pid} at n={n}");
                        prev = phys;
                        let rt = param_phys_to_norm(pid, phys);
                        assert!(
                            (rt - n).abs() < 1e-5,
                            "roundtrip error pid={pid} n={n} phys={phys} rt={rt}"
                        );
                    }
                }
            }
        }

        // Verify exact logarithmic midpoints
        assert!((param_norm_to_phys(PARAM_CUTOFF_HZ, 0.5) - 600.0).abs() < 1e-3);
        assert!((param_norm_to_phys(PARAM_CUTOFF_HZ, 1.0) - 18_000.0).abs() < 1e-2);
        assert!((param_norm_to_phys(PARAM_LFO_RATE_HZ, 1.0) - 25.0).abs() < 1e-4);
    }
}
