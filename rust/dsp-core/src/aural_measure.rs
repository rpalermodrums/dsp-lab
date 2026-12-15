use std::f32::consts::FRAC_1_SQRT_2;
use std::f64::consts::{PI, TAU};

use crate::offline_ops::zero_phase_filtfilt;
use crate::sinc_resampler::bessel_i0;
use crate::svf::SvfMode;

pub const AURAL_PROFILE_ID: &str = "dsplab_aural_measure/v1";
pub const STEM_EQ_PROFILE_ID: &str = "dsplab_stem_eq/v1";

const STFT_N: usize = 512;
const STFT_HOP: usize = 256;
const STFT_BINS: usize = STFT_N / 2 + 1;

const TP_PHASES: usize = 4;
const TP_TAPS: usize = 12;

/// Pure `measurement`-kind AURAL loudness, inter-sample true-peak, and spectral metrics
/// over an explicit `[analyzed_start_frame, analyzed_end_frame)` interval (`dsplab_aural_measure/v1`).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct AuralMetrics {
    pub integrated_lufs: f64,
    pub max_momentary_lufs: f64,
    pub max_short_term_lufs: f64,
    pub true_peak_dbtp: f64,
    pub true_peak_frame: usize,
    pub spectral_centroid_hz: f64,
    pub mean_spectral_flux: f64,
    pub analyzed_start_frame: usize,
    pub analyzed_end_frame: usize,
}

#[derive(Clone, Copy, Default)]
struct Biquad64 {
    b0: f64,
    b1: f64,
    b2: f64,
    a1: f64,
    a2: f64,
    z1: f64,
    z2: f64,
}

impl Biquad64 {
    #[inline]
    fn process(&mut self, x: f64) -> f64 {
        let y = self.b0 * x + self.z1;
        self.z1 = self.b1 * x - self.a1 * y + self.z2;
        self.z2 = self.b2 * x - self.a2 * y;
        y
    }
}

/// Construct ITU-R BS.1770-4 two-stage K-weighting biquad pair for `sample_rate`
/// via exact analog-prototype bilinear retuning (reproducing canonical 48 kHz Stage 1 & RLB Stage 2).
fn design_k_weighting_stages(sample_rate: f64) -> (Biquad64, Biquad64) {
    // Stage 1: Acoustic head-model high-shelf
    let f0_1 = 1681.974450955533_f64.min(sample_rate * 0.45);
    let gain_db_1 = 3.999843853973347_f64;
    let q_1 = 0.7071752369554196_f64;
    let k1 = (PI * f0_1 / sample_rate).tan();
    let vh = 10.0_f64.powf(gain_db_1 / 20.0);
    let vb = vh.powf(0.4996667741545416);
    let a0_1 = 1.0 + k1 / q_1 + k1 * k1;
    let stage1 = Biquad64 {
        b0: (vh + vb * k1 / q_1 + k1 * k1) / a0_1,
        b1: 2.0 * (k1 * k1 - vh) / a0_1,
        b2: (vh - vb * k1 / q_1 + k1 * k1) / a0_1,
        a1: 2.0 * (k1 * k1 - 1.0) / a0_1,
        a2: (1.0 - k1 / q_1 + k1 * k1) / a0_1,
        z1: 0.0,
        z2: 0.0,
    };

    // Stage 2: RLB high-pass weighting filter
    let f0_2 = 38.13547087602444_f64.min(sample_rate * 0.45);
    let q_2 = 0.5003270373238773_f64;
    let k2 = (PI * f0_2 / sample_rate).tan();
    let a0_2 = 1.0 + k2 / q_2 + k2 * k2;
    let stage2 = Biquad64 {
        b0: 1.0 / a0_2,
        b1: -2.0 / a0_2,
        b2: 1.0 / a0_2,
        a1: 2.0 * (k2 * k2 - 1.0) / a0_2,
        a2: (1.0 - k2 / q_2 + k2 * k2) / a0_2,
        z1: 0.0,
        z2: 0.0,
    };

    (stage1, stage2)
}

#[inline]
fn power_to_lufs(mean_sq_stereo_sum: f64) -> f64 {
    if mean_sq_stereo_sum <= 1e-14 {
        -120.0
    } else {
        -0.691 + 10.0 * mean_sq_stereo_sum.log10()
    }
}

fn build_true_peak_4x_table() -> [[f64; TP_TAPS]; TP_PHASES] {
    let beta = 5.0_f64;
    let inv_i0 = 1.0 / bessel_i0(beta);
    let radius = (TP_TAPS as f64) * 0.5; // 6.0
    let mut table = [[0.0_f64; TP_TAPS]; TP_PHASES];

    for (p, phase_taps) in table.iter_mut().enumerate() {
        let d = (p as f64) / (TP_PHASES as f64); // 0.0, 0.25, 0.50, 0.75
        let mut dc_sum = 0.0_f64;
        for (k, coeff) in phase_taps.iter_mut().enumerate() {
            let u = (k as f64 - 5.0) - d;
            let norm_u = u.abs() / radius;
            if norm_u >= 1.0 {
                *coeff = 0.0;
            } else {
                let win = bessel_i0(beta * (1.0 - norm_u * norm_u).sqrt()) * inv_i0;
                let sinc = if u.abs() < 1e-12 {
                    1.0
                } else {
                    (PI * u).sin() / (PI * u)
                };
                let w = sinc * win;
                *coeff = w;
                dc_sum += w;
            }
        }
        if dc_sum.abs() > 1e-15 {
            let inv_dc = 1.0 / dc_sum;
            for coeff in phase_taps.iter_mut() {
                *coeff *= inv_dc;
            }
        }
    }
    table
}

fn measure_true_peak_4x(
    slice_l: &[f32],
    slice_r: &[f32],
    start_frame: usize,
) -> (f64, usize) {
    let table = build_true_peak_4x_table();
    let n = slice_l.len();
    let n_isize = n as isize;
    let mut max_abs = 0.0_f64;
    let mut peak_offset = 0usize;

    for i in 0..n {
        let base = (i as isize) - 5;
        let mut frame_max = (slice_l[i].abs().max(slice_r[i].abs())) as f64;

        if base >= 0 && base + (TP_TAPS as isize) <= n_isize {
            let b = base as usize;
            let sl = &slice_l[b..b + TP_TAPS];
            let sr = &slice_r[b..b + TP_TAPS];
            for phase in &table[1..] {
                let mut acc_l = 0.0_f64;
                let mut acc_r = 0.0_f64;
                for k in 0..TP_TAPS {
                    let w = phase[k];
                    acc_l += w * (sl[k] as f64);
                    acc_r += w * (sr[k] as f64);
                }
                frame_max = frame_max.max(acc_l.abs()).max(acc_r.abs());
            }
        } else {
            for phase in &table[1..] {
                let mut acc_l = 0.0_f64;
                let mut acc_r = 0.0_f64;
                for (k, &w) in phase.iter().enumerate() {
                    let idx = base + (k as isize);
                    if idx >= 0 && idx < n_isize {
                        let u = idx as usize;
                        acc_l += w * (slice_l[u] as f64);
                        acc_r += w * (slice_r[u] as f64);
                    }
                }
                frame_max = frame_max.max(acc_l.abs()).max(acc_r.abs());
            }
        }

        if frame_max > max_abs {
            max_abs = frame_max;
            peak_offset = i;
        }
    }

    let dbtp = if max_abs <= 1e-12 {
        -120.0
    } else {
        20.0 * max_abs.log10()
    };
    (dbtp, start_frame + peak_offset)
}

#[derive(Clone, Copy, Default)]
struct Complex64 {
    re: f64,
    im: f64,
}

impl Complex64 {
    #[inline]
    fn new(re: f64, im: f64) -> Self {
        Self { re, im }
    }
    #[inline]
    fn norm_sq(self) -> f64 {
        self.re * self.re + self.im * self.im
    }
    #[inline]
    fn mul(self, o: Self) -> Self {
        Self {
            re: self.re * o.re - self.im * o.im,
            im: self.re * o.im + self.im * o.re,
        }
    }
}

fn fft_radix2_512(a: &mut [Complex64; STFT_N]) {
    let mut j = 0usize;
    for i in 1..STFT_N {
        let mut bit = STFT_N >> 1;
        while j & bit != 0 {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if i < j {
            a.swap(i, j);
        }
    }

    let mut len = 2usize;
    while len <= STFT_N {
        let ang = -TAU / (len as f64);
        let wlen = Complex64::new(ang.cos(), ang.sin());
        let half = len / 2;
        let mut i = 0usize;
        while i < STFT_N {
            let mut w = Complex64::new(1.0, 0.0);
            for k in 0..half {
                let u = a[i + k];
                let v = a[i + k + half].mul(w);
                a[i + k] = Complex64::new(u.re + v.re, u.im + v.im);
                a[i + k + half] = Complex64::new(u.re - v.re, u.im - v.im);
                w = w.mul(wlen);
            }
            i += len;
        }
        len <<= 1;
    }
}

fn measure_spectral_stft_512(slice_l: &[f32], slice_r: &[f32], sample_rate: f64) -> (f64, f64) {
    let n = slice_l.len();
    let mut window = [0.0_f64; STFT_N];
    for (i, w) in window.iter_mut().enumerate() {
        *w = 0.5 * (1.0 - (TAU * (i as f64) / (STFT_N as f64)).cos());
    }

    let mut buf_l = [Complex64::default(); STFT_N];
    let mut buf_r = [Complex64::default(); STFT_N];
    let mut prev_mag = [0.0_f64; STFT_BINS];
    let mut cur_mag = [0.0_f64; STFT_BINS];

    let bin_hz = sample_rate / (STFT_N as f64);
    let norm_scale = 1.0 / (STFT_N as f64);

    let mut total_weighted_hz = 0.0_f64;
    let mut total_power = 0.0_f64;
    let mut total_flux = 0.0_f64;
    let mut frame_count = 0usize;

    let mut pos = 0usize;
    loop {
        let avail = n.saturating_sub(pos).min(STFT_N);
        for i in 0..STFT_N {
            if i < avail {
                let w = window[i];
                buf_l[i] = Complex64::new((slice_l[pos + i] as f64) * w, 0.0);
                buf_r[i] = Complex64::new((slice_r[pos + i] as f64) * w, 0.0);
            } else {
                buf_l[i] = Complex64::default();
                buf_r[i] = Complex64::default();
            }
        }

        fft_radix2_512(&mut buf_l);
        fft_radix2_512(&mut buf_r);

        let mut hop_flux_sq = 0.0_f64;
        for k in 0..STFT_BINS {
            let power_k = (buf_l[k].norm_sq() + buf_r[k].norm_sq()) * (norm_scale * norm_scale);
            let mag_k = (0.5 * power_k).sqrt();
            cur_mag[k] = mag_k;

            let freq_k = (k as f64) * bin_hz;
            total_weighted_hz += freq_k * power_k;
            total_power += power_k;

            if frame_count > 0 {
                let diff = mag_k - prev_mag[k];
                if diff > 0.0 {
                    hop_flux_sq += diff * diff;
                }
            }
        }

        if frame_count > 0 {
            total_flux += hop_flux_sq.sqrt();
        }
        prev_mag.copy_from_slice(&cur_mag);
        frame_count += 1;

        if n < STFT_N || pos + STFT_HOP + STFT_N > n {
            break;
        }
        pos += STFT_HOP;
    }

    let centroid_hz = if total_power <= 1e-20 {
        0.0
    } else {
        total_weighted_hz / total_power
    };
    let mean_flux = if frame_count <= 1 {
        0.0
    } else {
        total_flux / ((frame_count - 1) as f64)
    };
    (centroid_hz, mean_flux)
}

/// Compute ITU-R BS.1770-4 loudness (momentary, short-term, two-stage gated integrated LUFS),
/// 4x polyphase FIR inter-sample True-Peak (`dBTP` + original frame index), and 512-pt STFT
/// spectral centroid & spectral flux strictly over `[start_frame, end_frame)`.
pub fn aural_measure_stereo(
    in_l: &[f32],
    in_r: &[f32],
    start_frame: usize,
    end_frame: usize,
    sample_rate: f64,
) -> Result<AuralMetrics, &'static str> {
    if in_l.is_empty() || in_l.len() != in_r.len() {
        return Err("Stereo buffers must be non-empty and equal in length");
    }
    if !sample_rate.is_finite() || sample_rate <= 0.0 {
        return Err("Sample rate must be finite and positive");
    }
    if start_frame >= end_frame || end_frame > in_l.len() {
        return Err("Invalid [start_frame, end_frame) slice bounds");
    }

    let slice_l = &in_l[start_frame..end_frame];
    let slice_r = &in_r[start_frame..end_frame];
    let n = slice_l.len();

    // 1. ITU-R BS.1770-4 Two-Stage K-Weighting + O(N) prefix-sum block energies
    let (mut s1_l, mut s2_l) = design_k_weighting_stages(sample_rate);
    let (mut s1_r, mut s2_r) = (s1_l, s2_l);

    let mut prefix_power = Vec::with_capacity(n + 1);
    prefix_power.push(0.0_f64);
    let mut running_sum = 0.0_f64;
    for i in 0..n {
        let yl = s2_l.process(s1_l.process(slice_l[i] as f64));
        let yr = s2_r.process(s1_r.process(slice_r[i] as f64));
        running_sum += yl * yl + yr * yr;
        prefix_power.push(running_sum);
    }

    let hop_frames = ((0.1 * sample_rate).round() as usize).max(1);
    let mom_frames = ((0.4 * sample_rate).round() as usize).max(1);
    let st_frames = ((3.0 * sample_rate).round() as usize).max(1);

    let mut gating_blocks = Vec::new();
    let mut max_momentary_lufs = -120.0_f64;

    if n >= mom_frames {
        let mut s = 0usize;
        while s + mom_frames <= n {
            let z = (prefix_power[s + mom_frames] - prefix_power[s]) / (mom_frames as f64);
            let lufs = power_to_lufs(z);
            if lufs > max_momentary_lufs {
                max_momentary_lufs = lufs;
            }
            gating_blocks.push(z);
            s += hop_frames;
        }
    } else {
        let z = prefix_power[n] / (n as f64);
        max_momentary_lufs = power_to_lufs(z);
        gating_blocks.push(z);
    }

    let mut max_short_term_lufs = -120.0_f64;
    if n >= st_frames {
        let mut s = 0usize;
        while s + st_frames <= n {
            let z = (prefix_power[s + st_frames] - prefix_power[s]) / (st_frames as f64);
            let lufs = power_to_lufs(z);
            if lufs > max_short_term_lufs {
                max_short_term_lufs = lufs;
            }
            s += hop_frames;
        }
    } else {
        max_short_term_lufs = power_to_lufs(prefix_power[n] / (n as f64));
    }

    // Two-stage BS.1770-4 gating: -70 LUFS absolute gate, then -10 LU relative gate
    let abs_gate_power = 10.0_f64.powf((-70.0 + 0.691) / 10.0);
    let mut abs_sum = 0.0_f64;
    let mut abs_count = 0usize;
    for &z in &gating_blocks {
        if z > abs_gate_power {
            abs_sum += z;
            abs_count += 1;
        }
    }

    let integrated_lufs = if abs_count == 0 {
        -120.0
    } else {
        let mean_abs = abs_sum / (abs_count as f64);
        let rel_gate_power = mean_abs * 0.1; // Exact -10 LU relative threshold
        let mut rel_sum = 0.0_f64;
        let mut rel_count = 0usize;
        for &z in &gating_blocks {
            if z > abs_gate_power && z > rel_gate_power {
                rel_sum += z;
                rel_count += 1;
            }
        }
        if rel_count == 0 {
            -120.0
        } else {
            power_to_lufs(rel_sum / (rel_count as f64))
        }
    };

    // 2. 4x polyphase FIR inter-sample True-Peak
    let (true_peak_dbtp, true_peak_frame) =
        measure_true_peak_4x(slice_l, slice_r, start_frame);

    // 3. 512-pt Hann STFT (hop 256) power-weighted centroid & mean spectral flux
    let (spectral_centroid_hz, mean_spectral_flux) =
        measure_spectral_stft_512(slice_l, slice_r, sample_rate);

    Ok(AuralMetrics {
        integrated_lufs,
        max_momentary_lufs,
        max_short_term_lufs,
        true_peak_dbtp,
        true_peak_frame,
        spectral_centroid_hz,
        mean_spectral_flux,
        analyzed_start_frame: start_frame,
        analyzed_end_frame: end_frame,
    })
}

/// Zero-phase Mid-Side stem EQ & separation (`dsplab_stem_eq/v1`).
/// Encodes `M = 0.5*(L+R)`, `S = 0.5*(L-R)`, optionally applies zero-phase `TptSvf`
/// highpass (`hp_hz > 20.0`) and lowpass (`20.0 < lp_hz < sample_rate * 0.48`),
/// applies `mid_gain` and `side_gain`, and decodes `out_l = M + S`, `out_r = M - S`.
pub fn stem_eq_mid_side(
    in_l: &[f32],
    in_r: &[f32],
    sample_rate: f64,
    hp_hz: f32,
    lp_hz: f32,
    mid_gain: f32,
    side_gain: f32,
    out_l: &mut [f32],
    out_r: &mut [f32],
) -> Result<(), &'static str> {
    if in_l.is_empty() || in_l.len() != in_r.len() {
        return Err("Stereo input buffers must be non-empty and equal in length");
    }
    let n = in_l.len();
    if out_l.len() < n || out_r.len() < n {
        return Err("Stereo output buffers lack capacity for num_frames");
    }
    if !sample_rate.is_finite()
        || sample_rate <= 0.0
        || !hp_hz.is_finite()
        || !lp_hz.is_finite()
        || !mid_gain.is_finite()
        || !side_gain.is_finite()
    {
        return Err("Invalid non-finite sample rate or EQ/gain parameters");
    }

    let mut mid = Vec::with_capacity(n);
    let mut side = Vec::with_capacity(n);
    for i in 0..n {
        let l = in_l[i];
        let r = in_r[i];
        mid.push(0.5 * (l + r));
        side.push(0.5 * (l - r));
    }

    let nyquist_guard = (sample_rate * 0.48) as f32;
    if hp_hz > 20.0 && nyquist_guard > 20.0 {
        let cutoff = hp_hz.min(nyquist_guard);
        zero_phase_filtfilt(&mut mid, sample_rate, cutoff, FRAC_1_SQRT_2, SvfMode::Highpass);
        zero_phase_filtfilt(&mut side, sample_rate, cutoff, FRAC_1_SQRT_2, SvfMode::Highpass);
    }

    if lp_hz > 20.0 && (lp_hz as f64) < sample_rate * 0.48 {
        zero_phase_filtfilt(&mut mid, sample_rate, lp_hz, FRAC_1_SQRT_2, SvfMode::Lowpass);
        zero_phase_filtfilt(&mut side, sample_rate, lp_hz, FRAC_1_SQRT_2, SvfMode::Lowpass);
    }

    for i in 0..n {
        let m = mid[i] * mid_gain;
        let s = side[i] * side_gain;
        out_l[i] = m + s;
        out_r[i] = m - s;
    }

    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn bs1770_4_k_weighting_loudness_and_4x_true_peak() {
        let sr = 48_000.0;
        let n = 96_000usize; // 2.0 s

        // 1. ITU-R BS.1770-4 calibration check:
        //    - At 997 Hz, 0 dBFS stereo sine measures ~ 0.00 LUFS (Stage 1 +0.691 dB cancels -0.691 offset).
        //    - At 200 Hz (flat K-weighting region), 0 dBFS stereo sine measures ~ -0.691 LUFS.
        let sine_1k: Vec<f32> = (0..n)
            .map(|i| (TAU * 997.0 * (i as f64) / sr).sin() as f32)
            .collect();
        let m_1k = aural_measure_stereo(&sine_1k, &sine_1k, 0, n, sr).unwrap();
        assert!(
            m_1k.integrated_lufs.abs() < 0.08,
            "Expected ~0.00 LUFS for 0 dBFS stereo 997 Hz sine per BS.1770-4, got {}",
            m_1k.integrated_lufs
        );
        assert!((m_1k.spectral_centroid_hz - 997.0).abs() < 25.0);
        assert_eq!(m_1k.analyzed_start_frame, 0);
        assert_eq!(m_1k.analyzed_end_frame, n);

        let amp_cal = 10.0_f64.powf(-0.691 / 20.0) as f32;
        let sine_1k_cal: Vec<f32> = sine_1k.iter().map(|&x| x * amp_cal).collect();
        let m_cal = aural_measure_stereo(&sine_1k_cal, &sine_1k_cal, 0, n, sr).unwrap();
        assert!(
            (m_cal.integrated_lufs - (-0.691)).abs() < 0.08,
            "Expected ~-0.691 LUFS for -0.691 dBFS stereo 997 Hz sine, got {}",
            m_cal.integrated_lufs
        );

        // Verify two-stage BS.1770-4 gating rejects trailing silence (-70 LUFS gate) & -20 LU background (-10 LU gate)
        // (Without gating, 2 s loud + 1 s silence + 1 s -20 dB would drop by ~3.0 LU to -3.05 LUFS;
        //  with BS.1770-4 gating, only the 3 overlapping 400 ms boundary blocks remain above -10 LU, staying within 0.4 LU!)
        let mut gated_sig = sine_1k.clone();
        gated_sig.extend(std::iter::repeat_n(0.0_f32, 48_000)); // 1.0 s silence
        gated_sig.extend(sine_1k[..48_000].iter().map(|&x| x * 0.1)); // 1.0 s at -20 dB (below -10 LU relative gate)
        let m_gated =
            aural_measure_stereo(&gated_sig, &gated_sig, 0, gated_sig.len(), sr).unwrap();
        assert!(
            (m_gated.integrated_lufs - m_1k.integrated_lufs).abs() < 0.45,
            "Two-stage gating failed to reject silence/-20 LU tail: gated={} vs steady={}",
            m_gated.integrated_lufs,
            m_1k.integrated_lufs
        );

        // Also check 44.1 kHz bilinear retuning matches 48 kHz within < 0.05 LU
        let sr_44 = 44_100.0;
        let n_44 = 88_200usize;
        let sine_1k_44: Vec<f32> = (0..n_44)
            .map(|i| (TAU * 997.0 * (i as f64) / sr_44).sin() as f32)
            .collect();
        let m_44 = aural_measure_stereo(&sine_1k_44, &sine_1k_44, 0, n_44, sr_44).unwrap();
        assert!(
            (m_44.integrated_lufs - m_1k.integrated_lufs).abs() < 0.05,
            "44.1 kHz vs 48 kHz K-weighting retuning diverged: {} vs {}",
            m_44.integrated_lufs,
            m_1k.integrated_lufs
        );

        // 2. +45° fs/4 cosine with 0 dBFS discrete samples (+1, -1, -1, +1, ...) -> ~ +3.01 dBTP (> +2.5 dBTP)
        // Embed inside [500, 2500) with sentinels outside to verify strict slice isolation!
        let total = 3_000usize;
        let mut tp_buf = vec![0.0_f32; total];
        for i in 0..500 {
            tp_buf[i] = 0.99;
        }
        for i in 500..2500 {
            let k = i - 500;
            // Smooth 32-sample fade-in/out to measure pure steady-state +3.01 dBTP without rectangular Gibbs step overshoot
            let env = if k < 32 {
                0.5 * (1.0 - (PI * (k as f64) / 32.0).cos())
            } else if k >= 2000 - 32 {
                0.5 * (1.0 - (PI * ((2000 - 1 - k) as f64) / 32.0).cos())
            } else {
                1.0
            };
            tp_buf[i] = (env * 2.0_f64.sqrt() * (PI * 0.5 * (k as f64) + PI * 0.25).cos()) as f32;
        }
        let m_tp = aural_measure_stereo(&tp_buf, &tp_buf, 500, 2500, sr).unwrap();
        assert!(
            (m_tp.true_peak_dbtp - 3.0103).abs() < 0.08,
            "Expected steady-state +45° fs/4 cosine true peak ~ +3.01 dBTP, got {}",
            m_tp.true_peak_dbtp
        );
        assert!(
            (500..2500).contains(&m_tp.true_peak_frame),
            "true_peak_frame {} out of [500, 2500)",
            m_tp.true_peak_frame
        );
    }

    #[test]
    fn stem_eq_mid_side_achieves_high_isolation() {
        let sr = 48_000.0;
        let n = 24_000usize;
        // Composite signal: Mid = 440 Hz, Side = 1760 Hz out-of-phase
        let mut in_l = vec![0.0_f32; n];
        let mut in_r = vec![0.0_f32; n];
        let mut mid_ref = vec![0.0_f32; n];
        for i in 0..n {
            let m = 0.5 * (TAU * 440.0 * (i as f64) / sr).sin() as f32;
            let s = 0.5 * (TAU * 1760.0 * (i as f64) / sr).sin() as f32;
            in_l[i] = m + s;
            in_r[i] = m - s;
            mid_ref[i] = m;
        }

        let mut out_l = vec![0.0_f32; n];
        let mut out_r = vec![0.0_f32; n];
        stem_eq_mid_side(&in_l, &in_r, sr, 0.0, 0.0, 1.0, 0.0, &mut out_l, &mut out_r).unwrap();

        let mut sig_pow = 0.0_f64;
        let mut err_pow = 0.0_f64;
        for i in 0..n {
            let m = mid_ref[i] as f64;
            let diff_l = (out_l[i] as f64) - m;
            let side_res = 0.5 * ((out_l[i] - out_r[i]) as f64);
            sig_pow += m * m;
            err_pow += diff_l * diff_l + side_res * side_res;
        }
        let isolation_db = 10.0 * (sig_pow / err_pow.max(1e-30)).log10();
        assert!(
            isolation_db > 60.0,
            "Expected > 60 dB Mid-vs-Side isolation, got {isolation_db:.2} dB"
        );
    }
}
