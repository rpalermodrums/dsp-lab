use std::f64::consts::PI;

pub const SINC_PROFILE_ID: &str = "dsplab_sinc/v1";
pub const SINC_TAPS_PER_BRANCH: usize = 32;
pub const SINC_NUM_BRANCHES: usize = 256;
pub const SINC_KAISER_BETA: f64 = 8.6;

const HALF_TAPS: isize = (SINC_TAPS_PER_BRANCH / 2) as isize; // 16

/// Exact output frame count for `KaiserSincResampler` (`dsplab_sinc/v1`).
#[inline]
pub fn sinc_output_frames(in_frames: usize, src_sr: f64, target_sr: f64) -> usize {
    if in_frames == 0
        || !src_sr.is_finite()
        || !target_sr.is_finite()
        || src_sr <= 0.0
        || target_sr <= 0.0
    {
        return 0;
    }
    ((in_frames as f64) * target_sr / src_sr).round() as usize
}

/// Zeroth-order modified Bessel function of the first kind `I_0(x)` via power series.
#[inline]
pub fn bessel_i0(x: f64) -> f64 {
    let half_x = 0.5 * x;
    let y = half_x * half_x;
    let mut sum = 1.0_f64;
    let mut term = 1.0_f64;
    let mut k = 1.0_f64;
    while term > 1e-16 * sum {
        term *= y / (k * k);
        sum += term;
        k += 1.0;
        if k > 64.0 {
            break;
        }
    }
    sum
}

#[inline]
fn normalized_sinc(x: f64) -> f64 {
    if x.abs() < 1e-12 {
        1.0
    } else {
        let pix = PI * x;
        pix.sin() / pix
    }
}

#[inline]
fn sample_endpoint_reflected(buf: &[f32], idx: isize) -> f64 {
    let n = buf.len() as isize;
    if idx >= 0 && idx < n {
        buf[idx as usize] as f64
    } else if n <= 1 {
        buf[0] as f64
    } else if idx < 0 {
        let mirror = (-idx).min(n - 1) as usize;
        2.0 * (buf[0] as f64) - (buf[mirror] as f64)
    } else {
        let over = idx - (n - 1);
        let mirror = (n - 1 - over).max(0) as usize;
        2.0 * (buf[(n - 1) as usize] as f64) - (buf[mirror] as f64)
    }
}

/// Kaiser-windowed (`beta = 8.6`, 32 taps × 256 polyphase branches + linear sub-branch
/// interpolation) polyphase sinc resampler (`dsplab_sinc/v1`).
pub struct KaiserSincResampler {
    src_sr: f64,
    target_sr: f64,
    cutoff_cycles_per_sample: f64,
    /// `(SINC_NUM_BRANCHES + 1)` branches of 32 taps (`b = 256` corresponds to `frac = 1.0`
    /// for seamless sub-branch linear interpolation across `[255/256, 1.0)`).
    table: Vec<[f64; SINC_TAPS_PER_BRANCH]>,
}

impl KaiserSincResampler {
    pub fn new(src_sr: f64, target_sr: f64) -> Result<Self, &'static str> {
        if !src_sr.is_finite() || !target_sr.is_finite() || src_sr <= 0.0 || target_sr <= 0.0 {
            return Err("Sample rates must be finite and strictly positive");
        }

        let cutoff_cycles_per_sample = 1.0_f64.min(target_sr / src_sr) * 0.47;
        let inv_i0_beta = 1.0 / bessel_i0(SINC_KAISER_BETA);
        let radius = HALF_TAPS as f64; // 16.0

        let mut table = vec![[0.0_f64; SINC_TAPS_PER_BRANCH]; SINC_NUM_BRANCHES + 1];
        for (b, branch) in table.iter_mut().enumerate() {
            let frac = (b as f64) / (SINC_NUM_BRANCHES as f64);
            let mut dc_sum = 0.0_f64;

            for (k, coeff) in branch.iter_mut().enumerate() {
                // Tap k multiplies input[base_idx - (HALF_TAPS - 1) + k],
                // so offset from evaluation time (base_idx + frac) is:
                // u = (k - 15) - frac, spanning [-16.0, +16.0].
                let u = (k as f64 - (HALF_TAPS - 1) as f64) - frac;
                let norm_u = u.abs() / radius;
                if norm_u >= 1.0 {
                    *coeff = 0.0;
                } else {
                    let kaiser_arg = SINC_KAISER_BETA * (1.0 - norm_u * norm_u).sqrt();
                    let window = bessel_i0(kaiser_arg) * inv_i0_beta;
                    let ideal_lp =
                        2.0 * cutoff_cycles_per_sample * normalized_sinc(2.0 * cutoff_cycles_per_sample * u);
                    let w = ideal_lp * window;
                    *coeff = w;
                    dc_sum += w;
                }
            }

            if dc_sum.abs() > 1e-15 {
                let inv_dc = 1.0 / dc_sum;
                for coeff in branch.iter_mut() {
                    *coeff *= inv_dc;
                }
            }
        }

        Ok(Self {
            src_sr,
            target_sr,
            cutoff_cycles_per_sample,
            table,
        })
    }

    #[inline]
    pub fn src_sr(&self) -> f64 {
        self.src_sr
    }

    #[inline]
    pub fn target_sr(&self) -> f64 {
        self.target_sr
    }

    #[inline]
    pub fn cutoff_cycles_per_sample(&self) -> f64 {
        self.cutoff_cycles_per_sample
    }

    #[inline]
    pub fn output_frames(&self, in_frames: usize) -> usize {
        sinc_output_frames(in_frames, self.src_sr, self.target_sr)
    }

    pub fn resample_mono(&self, input: &[f32], output: &mut [f32]) -> Result<usize, &'static str> {
        if input.is_empty() {
            return Err("Input buffer must not be empty");
        }
        let out_frames = self.output_frames(input.len());
        if out_frames == 0 {
            return Err("Computed output frame count is zero");
        }
        if output.len() < out_frames {
            return Err("Output buffer capacity is smaller than required output_frames");
        }

        if (self.src_sr - self.target_sr).abs() < 1e-12 && out_frames == input.len() {
            output[..out_frames].copy_from_slice(input);
            return Ok(out_frames);
        }

        let step = self.src_sr / self.target_sr;
        let in_len = input.len() as isize;
        let first_tap_offset = -(HALF_TAPS - 1); // -15

        for (m, out_sample) in output[..out_frames].iter_mut().enumerate() {
            let src_pos = (m as f64) * step;
            let base_idx = src_pos.floor() as isize;
            let frac = (src_pos - (base_idx as f64)).clamp(0.0, 1.0 - 1e-15);

            let branch_pos = frac * (SINC_NUM_BRANCHES as f64);
            let b0 = (branch_pos as usize).min(SINC_NUM_BRANCHES - 1);
            let alpha = branch_pos - (b0 as f64);
            let one_minus_alpha = 1.0 - alpha;

            let br0 = &self.table[b0];
            let br1 = &self.table[b0 + 1];

            let start_idx = base_idx + first_tap_offset;
            let mut acc = 0.0_f64;

            if start_idx >= 0 && start_idx + (SINC_TAPS_PER_BRANCH as isize) <= in_len {
                let s0 = start_idx as usize;
                let slice = &input[s0..s0 + SINC_TAPS_PER_BRANCH];
                for k in 0..SINC_TAPS_PER_BRANCH {
                    let w = one_minus_alpha * br0[k] + alpha * br1[k];
                    acc += w * (slice[k] as f64);
                }
            } else {
                for k in 0..SINC_TAPS_PER_BRANCH {
                    let w = one_minus_alpha * br0[k] + alpha * br1[k];
                    let x = sample_endpoint_reflected(input, start_idx + (k as isize));
                    acc += w * x;
                }
            }

            *out_sample = acc as f32;
        }

        Ok(out_frames)
    }

    pub fn resample_stereo(
        &self,
        in_l: &[f32],
        in_r: &[f32],
        out_l: &mut [f32],
        out_r: &mut [f32],
    ) -> Result<usize, &'static str> {
        if in_l.is_empty() || in_l.len() != in_r.len() {
            return Err("Stereo input buffers must be non-empty and equal in length");
        }
        let out_frames = self.output_frames(in_l.len());
        if out_l.len() < out_frames || out_r.len() < out_frames {
            return Err("Stereo output buffers lack capacity for output_frames");
        }
        self.resample_mono(in_l, &mut out_l[..out_frames])?;
        self.resample_mono(in_r, &mut out_r[..out_frames])?;
        Ok(out_frames)
    }
}

/// Convenience helper constructing `KaiserSincResampler` and resampling stereo buffers.
pub fn sinc_resample_stereo(
    in_l: &[f32],
    in_r: &[f32],
    src_sr: f64,
    target_sr: f64,
    out_l: &mut [f32],
    out_r: &mut [f32],
) -> Result<usize, &'static str> {
    let resampler = KaiserSincResampler::new(src_sr, target_sr)?;
    resampler.resample_stereo(in_l, in_r, out_l, out_r)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn kaiser_branches_are_unity_dc_normalized_and_continuous() {
        let rs = KaiserSincResampler::new(48_000.0, 44_100.0).unwrap();
        assert!((rs.cutoff_cycles_per_sample() - (44_100.0 / 48_000.0) * 0.47).abs() < 1e-12);
        for b in 0..=SINC_NUM_BRANCHES {
            let dc: f64 = rs.table[b].iter().sum();
            assert!((dc - 1.0).abs() < 1e-12, "Branch {b} DC sum was {dc}");
        }
        // Check seamless boundary between branch 256 (frac = 1.0) and branch 0 (frac = 0.0 shifted by 1)
        assert_eq!(rs.table[SINC_NUM_BRANCHES][0], 0.0);
        assert_eq!(rs.table[0][SINC_TAPS_PER_BRANCH - 1], 0.0);
        for k in 0..(SINC_TAPS_PER_BRANCH - 1) {
            let diff = (rs.table[SINC_NUM_BRANCHES][k + 1] - rs.table[0][k]).abs();
            assert!(diff < 1e-13, "Polyphase wrap discontinuity at tap {k}: {diff}");
        }
    }

    #[test]
    fn roundtrip_44k1_to_48k_to_44k1_sine_snr_and_frame0_alignment() {
        let sr_a = 44_100.0;
        let sr_b = 48_000.0;
        let n_a = 22_050usize; // 0.5 s
        let freq = 1000.0;

        let in_l: Vec<f32> = (0..n_a)
            .map(|i| (2.0 * PI * freq * (i as f64) / sr_a).sin() as f32)
            .collect();
        let in_r: Vec<f32> = (0..n_a)
            .map(|i| (2.0 * PI * freq * (i as f64) / sr_a).cos() as f32)
            .collect();

        let n_b = sinc_output_frames(n_a, sr_a, sr_b);
        assert_eq!(n_b, 24_000);
        let mut mid_l = vec![0.0_f32; n_b];
        let mut mid_r = vec![0.0_f32; n_b];
        let written_b =
            sinc_resample_stereo(&in_l, &in_r, sr_a, sr_b, &mut mid_l, &mut mid_r).unwrap();
        assert_eq!(written_b, n_b);

        // Frame 0 alignment: sin(0) == 0.0, cos(0) == 1.0
        assert!(mid_l[0].abs() < 1e-6, "Frame 0 sin alignment off: {}", mid_l[0]);
        assert!((mid_r[0] - 1.0).abs() < 1e-6, "Frame 0 cos alignment off: {}", mid_r[0]);

        let n_back = sinc_output_frames(n_b, sr_b, sr_a);
        assert_eq!(n_back, n_a);
        let mut out_l = vec![0.0_f32; n_back];
        let mut out_r = vec![0.0_f32; n_back];
        let written_back =
            sinc_resample_stereo(&mid_l, &mid_r, sr_b, sr_a, &mut out_l, &mut out_r).unwrap();
        assert_eq!(written_back, n_a);

        let mut sig_pow = 0.0_f64;
        let mut err_pow = 0.0_f64;
        for i in 0..n_a {
            let s = in_l[i] as f64;
            let e = (out_l[i] as f64) - s;
            sig_pow += s * s;
            err_pow += e * e;
        }
        let snr_db = 10.0 * (sig_pow / err_pow.max(1e-30)).log10();
        assert!(
            snr_db > 75.0,
            "Expected 44.1k->48k->44.1k roundtrip SNR > 75 dB, got {snr_db:.2} dB"
        );
    }

    #[test]
    fn downsample_anti_aliasing_suppresses_above_target_nyquist() {
        let src_sr = 96_000.0;
        let target_sr = 48_000.0;
        let n_in = 9_600usize;
        // 32 kHz tone is above 48 kHz Nyquist (24 kHz) and must be strongly attenuated
        let high_tone: Vec<f32> = (0..n_in)
            .map(|i| (2.0 * PI * 32_000.0 * (i as f64) / src_sr).sin() as f32)
            .collect();
        let n_out = sinc_output_frames(n_in, src_sr, target_sr);
        let mut out_l = vec![0.0_f32; n_out];
        let mut out_r = vec![0.0_f32; n_out];
        sinc_resample_stereo(&high_tone, &high_tone, src_sr, target_sr, &mut out_l, &mut out_r)
            .unwrap();

        let rms: f64 = (out_l[64..n_out - 64]
            .iter()
            .map(|&x| (x as f64) * (x as f64))
            .sum::<f64>()
            / ((n_out - 128) as f64))
            .sqrt();
        assert!(rms < 1e-4, "Expected >80 dB stopband alias rejection, got rms={rms:.3e}");
    }
}
