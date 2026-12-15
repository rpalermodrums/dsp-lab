use std::f64::consts::{PI, TAU};

pub const PVOC_PROFILE_ID: &str = "dsplab_pvoc_transient/v1";
pub const PVOC_FFT_SIZE: usize = 1024;
pub const PVOC_SYNTH_HOP: usize = 256; // 75% overlap Hann COLA

const HALF_FFT: usize = PVOC_FFT_SIZE / 2;
const BINS: usize = HALF_FFT + 1;
const COLA_SCALE: f64 = 2.0 / 3.0; // Exact unity gain for w_anal * w_synth at 75% Hann overlap

/// Exact output frame count for `TransientPhaseVocoder` (`dsplab_pvoc_transient/v1`).
#[inline]
pub fn pvoc_output_frames(in_frames: usize, stretch_ratio: f64) -> usize {
    if in_frames == 0 || !stretch_ratio.is_finite() || stretch_ratio <= 0.0 {
        return 0;
    }
    ((in_frames as f64) * stretch_ratio).round() as usize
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
    fn mag(self) -> f64 {
        self.re.hypot(self.im)
    }

    #[inline]
    fn phase(self) -> f64 {
        self.im.atan2(self.re)
    }

    #[inline]
    fn conj(self) -> Self {
        Self {
            re: self.re,
            im: -self.im,
        }
    }

    #[inline]
    fn add(self, o: Self) -> Self {
        Self {
            re: self.re + o.re,
            im: self.im + o.im,
        }
    }

    #[inline]
    fn sub(self, o: Self) -> Self {
        Self {
            re: self.re - o.re,
            im: self.im - o.im,
        }
    }

    #[inline]
    fn mul(self, o: Self) -> Self {
        Self {
            re: self.re * o.re - self.im * o.im,
            im: self.re * o.im + self.im * o.re,
        }
    }
}

#[inline]
fn wrap_pi(angle: f64) -> f64 {
    angle - TAU * (angle / TAU).round()
}

fn fft_radix2_1024(a: &mut [Complex64; PVOC_FFT_SIZE], inverse: bool) {
    let mut j = 0usize;
    for i in 1..PVOC_FFT_SIZE {
        let mut bit = PVOC_FFT_SIZE >> 1;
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
    while len <= PVOC_FFT_SIZE {
        let ang = (if inverse { TAU } else { -TAU }) / (len as f64);
        let wlen = Complex64::new(ang.cos(), ang.sin());
        let half = len / 2;
        let mut i = 0usize;
        while i < PVOC_FFT_SIZE {
            let mut w = Complex64::new(1.0, 0.0);
            for k in 0..half {
                let u = a[i + k];
                let v = a[i + k + half].mul(w);
                a[i + k] = u.add(v);
                a[i + k + half] = u.sub(v);
                w = w.mul(wlen);
            }
            i += len;
        }
        len <<= 1;
    }

    if inverse {
        let inv_n = 1.0 / (PVOC_FFT_SIZE as f64);
        for c in a.iter_mut() {
            c.re *= inv_n;
            c.im *= inv_n;
        }
    }
}

struct ChannelPvocState {
    prev_anal_phase: [f64; BINS],
    prev_synth_phase: [f64; BINS],
    new_synth_phase: [f64; BINS],
    prev_mag: [f64; BINS],
    mag: [f64; BINS],
    anal_phase: [f64; BINS],
    spec: [Complex64; BINS],
    fft_buf: [Complex64; PVOC_FFT_SIZE],
}

impl ChannelPvocState {
    fn new() -> Self {
        Self {
            prev_anal_phase: [0.0; BINS],
            prev_synth_phase: [0.0; BINS],
            new_synth_phase: [0.0; BINS],
            prev_mag: [0.0; BINS],
            mag: [0.0; BINS],
            anal_phase: [0.0; BINS],
            spec: [Complex64::default(); BINS],
            fft_buf: [Complex64::default(); PVOC_FFT_SIZE],
        }
    }

    fn analyze(&mut self, signal: &[f32], a_int: isize, window: &[f64; PVOC_FFT_SIZE]) {
        let n_in = signal.len() as isize;
        for i in 0..PVOC_FFT_SIZE {
            let idx = a_int + (i as isize);
            let sample = if idx >= 0 && idx < n_in {
                signal[idx as usize] as f64
            } else {
                0.0
            };
            self.fft_buf[i] = Complex64::new(sample * window[i], 0.0);
        }
        fft_radix2_1024(&mut self.fft_buf, false);
        for k in 0..BINS {
            let c = self.fft_buf[k];
            self.spec[k] = c;
            self.mag[k] = c.mag();
            self.anal_phase[k] = c.phase();
        }
    }

    fn synthesize(
        &mut self,
        actual_ha: f64,
        reset_phase: bool,
        peaks_scratch: &mut Vec<usize>,
        window: &[f64; PVOC_FFT_SIZE],
        accum: &mut [f64],
        out_offset: usize,
    ) {
        if reset_phase {
            self.new_synth_phase.copy_from_slice(&self.anal_phase);
            // spec[0..BINS] already holds analysis complex values
        } else {
            peaks_scratch.clear();
            for k in 0..BINS {
                let left_ok = k == 0 || self.mag[k] >= self.mag[k - 1];
                let right_ok = if k + 1 < BINS {
                    self.mag[k] > self.mag[k + 1]
                } else {
                    true
                };
                if left_ok && right_ok {
                    peaks_scratch.push(k);
                }
            }
            if peaks_scratch.is_empty() {
                peaks_scratch.push(0);
            }

            // Identity phase-locking around local magnitude peaks (Laroche & Dolson 1999)
            for (idx, &p) in peaks_scratch.iter().enumerate() {
                let reg_start = if idx == 0 {
                    0
                } else {
                    (peaks_scratch[idx - 1] + p) / 2 + 1
                };
                let reg_end = if idx + 1 == peaks_scratch.len() {
                    BINS
                } else {
                    (p + peaks_scratch[idx + 1]) / 2 + 1
                };

                let omega_p = TAU * (p as f64) / (PVOC_FFT_SIZE as f64);
                let inst_omega = if actual_ha > 0.0 {
                    let expected = omega_p * actual_ha;
                    let delta = wrap_pi((self.anal_phase[p] - self.prev_anal_phase[p]) - expected);
                    omega_p + delta / actual_ha
                } else {
                    omega_p
                };

                let synth_peak =
                    wrap_pi(self.prev_synth_phase[p] + inst_omega * (PVOC_SYNTH_HOP as f64));
                let theta = synth_peak - self.anal_phase[p];
                let rot = Complex64::new(theta.cos(), theta.sin());

                for k in reg_start..reg_end {
                    self.new_synth_phase[k] = wrap_pi(self.anal_phase[k] + theta);
                    self.spec[k] = self.spec[k].mul(rot);
                }
            }
        }

        // Enforce Hermitian symmetry for real-valued inverse FFT
        self.fft_buf[0] = Complex64::new(self.spec[0].re, 0.0);
        self.fft_buf[HALF_FFT] = Complex64::new(self.spec[HALF_FFT].re, 0.0);
        for k in 1..HALF_FFT {
            let c = self.spec[k];
            self.fft_buf[k] = c;
            self.fft_buf[PVOC_FFT_SIZE - k] = c.conj();
        }

        fft_radix2_1024(&mut self.fft_buf, true);

        for i in 0..PVOC_FFT_SIZE {
            accum[out_offset + i] += self.fft_buf[i].re * window[i] * COLA_SCALE;
        }

        self.prev_anal_phase.copy_from_slice(&self.anal_phase);
        self.prev_synth_phase.copy_from_slice(&self.new_synth_phase);
        self.prev_mag.copy_from_slice(&self.mag);
    }
}

/// Pitch-preserving stereo phase vocoder (`N = 1024`, `Hs = 256`) with Laroche-Dolson
/// identity phase-locking and spectral-flux transient phase reset (`dsplab_pvoc_transient/v1`).
pub struct TransientPhaseVocoder {
    window: [f64; PVOC_FFT_SIZE],
    transient_flux_multiplier: f64,
}

impl Default for TransientPhaseVocoder {
    fn default() -> Self {
        Self::new()
    }
}

impl TransientPhaseVocoder {
    pub fn new() -> Self {
        let mut window = [0.0_f64; PVOC_FFT_SIZE];
        for (i, w) in window.iter_mut().enumerate() {
            *w = 0.5 * (1.0 - (TAU * (i as f64) / (PVOC_FFT_SIZE as f64)).cos());
        }
        Self {
            window,
            transient_flux_multiplier: 2.5,
        }
    }

    pub fn process_stereo(
        &self,
        in_l: &[f32],
        in_r: &[f32],
        sample_rate: f64,
        stretch_ratio: f64,
        out_l: &mut [f32],
        out_r: &mut [f32],
    ) -> Result<usize, &'static str> {
        if in_l.is_empty() || in_l.len() != in_r.len() {
            return Err("Stereo input buffers must be non-empty and equal in length");
        }
        if !sample_rate.is_finite() || sample_rate <= 0.0 {
            return Err("Sample rate must be finite and positive");
        }
        if !stretch_ratio.is_finite() || stretch_ratio <= 0.02 || stretch_ratio > 50.0 {
            return Err("Stretch ratio must be finite and within (0.02, 50.0]");
        }

        let in_frames = in_l.len();
        let out_frames = pvoc_output_frames(in_frames, stretch_ratio);
        if out_frames == 0 {
            return Err("Computed output frame count is zero");
        }
        if out_l.len() < out_frames || out_r.len() < out_frames {
            return Err("Output buffers lack capacity for pvoc_output_frames");
        }

        if (stretch_ratio - 1.0).abs() < 1e-12 && out_frames == in_frames {
            out_l[..out_frames].copy_from_slice(in_l);
            out_r[..out_frames].copy_from_slice(in_r);
            return Ok(out_frames);
        }

        // Pre-pad by (N - Hs) = 768 synthesis samples so output sample 0 has full 4-window COLA coverage
        let pre_pad = PVOC_FFT_SIZE - PVOC_SYNTH_HOP;
        let total_synth_span = pre_pad + out_frames;
        let num_hops = total_synth_span.div_ceil(PVOC_SYNTH_HOP) + 1;
        let accum_len = num_hops * PVOC_SYNTH_HOP + PVOC_FFT_SIZE;

        let mut accum_l = vec![0.0_f64; accum_len];
        let mut accum_r = vec![0.0_f64; accum_len];
        let mut state_l = Box::new(ChannelPvocState::new());
        let mut state_r = Box::new(ChannelPvocState::new());
        let mut peaks_scratch = Vec::with_capacity(BINS / 2);

        let mut prev_a_int: isize = 0;
        let mut flux_running_avg = 0.0_f64;
        let mut flux_initialized = false;

        for s in 0..num_hops {
            let synth_offset = s * PVOC_SYNTH_HOP;
            // Center of synthesis window in output coordinates [0, out_frames):
            let out_center =
                (synth_offset as f64) - (pre_pad as f64) + (HALF_FFT as f64);
            let in_center = out_center / stretch_ratio;
            let a_start = in_center - (HALF_FFT as f64);
            let a_int = a_start.round() as isize;

            state_l.analyze(in_l, a_int, &self.window);
            state_r.analyze(in_r, a_int, &self.window);

            // Half-wave rectified stereo spectral flux & energy norm
            let mut flux_sq = 0.0_f64;
            let mut energy_sq = 0.0_f64;
            for k in 0..BINS {
                let dl = (state_l.mag[k] - state_l.prev_mag[k]).max(0.0);
                let dr = (state_r.mag[k] - state_r.prev_mag[k]).max(0.0);
                flux_sq += dl * dl + dr * dr;
                energy_sq +=
                    state_l.mag[k] * state_l.mag[k] + state_r.mag[k] * state_r.mag[k];
            }
            let flux = flux_sq.sqrt();
            let energy_norm = energy_sq.sqrt();

            let reset_phase = if s == 0 {
                true
            } else if in_center >= 0.0 && in_center < (in_frames as f64) {
                if !flux_initialized {
                    flux_running_avg = flux.max(energy_norm * 0.06);
                    flux_initialized = true;
                    false
                } else {
                    let floor = energy_norm * 0.08 + 1e-3;
                    let threshold = self.transient_flux_multiplier * flux_running_avg.max(floor);
                    let is_spike = flux > threshold;
                    flux_running_avg = 0.85 * flux_running_avg + 0.15 * flux;
                    is_spike
                }
            } else {
                false
            };

            let actual_ha = if s == 0 {
                (PVOC_SYNTH_HOP as f64) / stretch_ratio
            } else {
                (a_int - prev_a_int) as f64
            };
            prev_a_int = a_int;

            state_l.synthesize(
                actual_ha,
                reset_phase,
                &mut peaks_scratch,
                &self.window,
                &mut accum_l,
                synth_offset,
            );
            state_r.synthesize(
                actual_ha,
                reset_phase,
                &mut peaks_scratch,
                &self.window,
                &mut accum_r,
                synth_offset,
            );
        }

        for i in 0..out_frames {
            out_l[i] = accum_l[pre_pad + i] as f32;
            out_r[i] = accum_r[pre_pad + i] as f32;
        }

        Ok(out_frames)
    }
}

/// Convenience helper for pitch-preserving stereo time-stretching (`dsplab_pvoc_transient/v1`).
pub fn pvoc_time_stretch_stereo(
    in_l: &[f32],
    in_r: &[f32],
    sample_rate: f64,
    stretch_ratio: f64,
    out_l: &mut [f32],
    out_r: &mut [f32],
) -> Result<usize, &'static str> {
    let pvoc = TransientPhaseVocoder::new();
    pvoc.process_stereo(in_l, in_r, sample_rate, stretch_ratio, out_l, out_r)
}

#[allow(dead_code)]
const _PI_REF: f64 = PI;

#[cfg(test)]
mod tests {
    use super::*;

    fn dominant_dft_freq_hz(signal: &[f32], sample_rate: f64, min_hz: f64, max_hz: f64) -> f64 {
        // Measure frequency with 1 Hz resolution via exact Goertzel/DFT scan on interior steady region
        let start = signal.len() / 6;
        let end = signal.len() - start;
        let slice = &signal[start..end];
        let mut best_freq = min_hz;
        let mut best_pow = -1.0_f64;
        let mut f = min_hz;
        while f <= max_hz {
            let omega = TAU * f / sample_rate;
            let mut re = 0.0_f64;
            let mut im = 0.0_f64;
            for (n, &x) in slice.iter().enumerate() {
                let ang = omega * (n as f64);
                re += (x as f64) * ang.cos();
                im -= (x as f64) * ang.sin();
            }
            let pow = re * re + im * im;
            if pow > best_pow {
                best_pow = pow;
                best_freq = f;
            }
            f += 0.5;
        }
        best_freq
    }

    #[test]
    fn phase_vocoder_preserves_440hz_pitch_at_0_8x_and_1_25x() {
        let sr = 48_000.0;
        let in_frames = 24_000usize; // 0.5 s
        let target_hz = 440.0;

        let in_l: Vec<f32> = (0..in_frames)
            .map(|i| (TAU * target_hz * (i as f64) / sr).sin() as f32 * 0.8)
            .collect();
        let in_r: Vec<f32> = (0..in_frames)
            .map(|i| (TAU * target_hz * (i as f64) / sr).cos() as f32 * 0.8)
            .collect();

        for &ratio in &[0.8_f64, 1.25_f64] {
            let out_frames = pvoc_output_frames(in_frames, ratio);
            assert_eq!(out_frames, ((in_frames as f64) * ratio).round() as usize);

            let mut out_l = vec![0.0_f32; out_frames];
            let mut out_r = vec![0.0_f32; out_frames];
            let written =
                pvoc_time_stretch_stereo(&in_l, &in_r, sr, ratio, &mut out_l, &mut out_r)
                    .unwrap();
            assert_eq!(written, out_frames);
            assert!(out_l.iter().all(|x| x.is_finite()));
            assert!(out_r.iter().all(|x| x.is_finite()));

            let dom_l = dominant_dft_freq_hz(&out_l, sr, 350.0, 550.0);
            let dom_r = dominant_dft_freq_hz(&out_r, sr, 350.0, 550.0);
            assert!(
                (dom_l - target_hz).abs() <= 2.0,
                "Ratio {ratio}: expected 440 Hz on L, got {dom_l} Hz"
            );
            assert!(
                (dom_r - target_hz).abs() <= 2.0,
                "Ratio {ratio}: expected 440 Hz on R, got {dom_r} Hz"
            );
        }
    }

    #[test]
    fn phase_vocoder_preserves_transient_attack_energy() {
        let sr = 48_000.0;
        let in_frames = 16_000usize;
        let mut in_l = vec![0.0_f32; in_frames];
        // Sharp percussive transient burst at frame 6000
        let hit_frame = 6_000usize;
        for i in 0..400 {
            let env = (-(i as f64) / 60.0).exp();
            let click = ((TAU * 180.0 * (i as f64) / sr).sin()
                + 0.7 * (TAU * 1900.0 * (i as f64) / sr).sin()
                + 0.5 * (TAU * 5200.0 * (i as f64) / sr).cos())
                * env;
            in_l[hit_frame + i] = (click * 0.5) as f32;
        }

        let ratio = 1.5;
        let out_frames = pvoc_output_frames(in_frames, ratio);
        let mut out_l = vec![0.0_f32; out_frames];
        let mut out_r = vec![0.0_f32; out_frames];
        pvoc_time_stretch_stereo(&in_l, &in_l, sr, ratio, &mut out_l, &mut out_r).unwrap();

        let expected_hit = ((hit_frame as f64) * ratio).round() as usize;
        let window_peak = out_l[expected_hit.saturating_sub(512)..(expected_hit + 768).min(out_frames)]
            .iter()
            .fold(0.0_f32, |acc, &x| acc.max(x.abs()));
        assert!(
            window_peak > 0.25,
            "Transient peak smeared too low at stretched position: {window_peak}"
        );
    }
}
