use std::f32::consts::PI;

/// 4-pole (24 dB/oct) nonlinear zero-delay-feedback (ZDF) Moog-style ladder filter.
/// Uses 4 cascaded 1-pole TPT integrator stages with tanh nonlinearities and denormal flushing.
#[derive(Clone, Debug)]
pub struct LadderFilter {
    sample_rate: f64,
    cutoff_hz: f32,
    resonance: f32,
    g_coeff: f32,
    k: f32,
    s: [f32; 4],
}

impl Default for LadderFilter {
    fn default() -> Self {
        let mut f = Self {
            sample_rate: 48_000.0,
            cutoff_hz: 1200.0,
            resonance: 0.0,
            g_coeff: 0.0,
            k: 0.0,
            s: [0.0; 4],
        };
        f.update_coefficients();
        f
    }
}

impl LadderFilter {
    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        self.update_coefficients();
    }

    pub fn reset(&mut self) {
        self.s = [0.0; 4];
    }

    /// Sets cutoff frequency in Hz and normalized resonance in `[0.0, 1.0]`.
    #[inline]
    pub fn set_params(&mut self, cutoff_hz: f32, resonance: f32) {
        self.cutoff_hz = cutoff_hz.clamp(20.0, (self.sample_rate * 0.45) as f32);
        self.resonance = resonance.clamp(0.0, 1.0);
        self.update_coefficients();
    }

    #[inline]
    fn flush_denormal(x: f32) -> f32 {
        if x.abs() < 1.0e-20 {
            0.0
        } else {
            x
        }
    }

    #[inline]
    fn update_coefficients(&mut self) {
        let g = (PI * self.cutoff_hz / self.sample_rate as f32).tan();
        self.g_coeff = g / (1.0 + g);
        // k = 4.0 is the linear self-oscillation threshold; tanh bounds self-oscillation smoothly.
        self.k = self.resonance * 4.0;
    }

    #[inline]
    pub fn process_sample(&mut self, input: f32) -> f32 {
        let g = self.g_coeff;
        let g2 = g * g;
        let g3 = g2 * g;
        let g4 = g2 * g2;

        // Zero-delay feedback prediction across the 4 cascaded 1-pole TPT stages
        let s_sum = g3 * self.s[0] + g2 * self.s[1] + g * self.s[2] + self.s[3];
        let u = (input - self.k * s_sum) / (1.0 + self.k * g4);

        let mut x = u.tanh();
        for stage in &mut self.s {
            let v = (x - *stage) * g;
            let y = v + *stage;
            *stage = Self::flush_denormal(y + v);
            x = y.tanh();
        }
        x
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ladder_small_signal_dc_gain() {
        let mut f = LadderFilter::default();
        f.prepare(48_000.0);
        f.set_params(1000.0, 0.0);

        let amp = 0.01_f32;
        let mut dc_sum = 0.0_f64;
        for i in 0..8192 {
            let y = f.process_sample(if i == 0 { amp } else { 0.0 });
            assert!(y.is_finite());
            dc_sum += y as f64;
        }
        let gain = dc_sum / amp as f64;
        assert!((gain - 1.0).abs() < 1e-2, "gain={gain}");
    }

    #[test]
    fn ladder_self_oscillation_bounded_and_finite() {
        let mut f = LadderFilter::default();
        f.prepare(48_000.0);
        f.set_params(800.0, 1.0);

        let mut peak = 0.0_f32;
        for i in 0..8192 {
            let x = if i == 0 { 0.5 } else { 0.0 };
            let y = f.process_sample(x);
            assert!(y.is_finite(), "non-finite output at sample {i}");
            assert!(y.abs() <= 1.05, "unbounded output {y} at sample {i}");
            if i > 1000 {
                peak = peak.max(y.abs());
            }
        }
        assert!(peak > 0.01, "expected sustained oscillation, got peak={peak}");
    }
}
