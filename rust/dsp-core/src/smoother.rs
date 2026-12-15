#[derive(Clone, Debug)]
pub struct OnePoleSmoother {
    sample_rate: f64,
    alpha: f32,
    current: f32,
    target: f32,
}

impl Default for OnePoleSmoother {
    fn default() -> Self {
        Self {
            sample_rate: 48_000.0,
            alpha: 1.0,
            current: 0.0,
            target: 0.0,
        }
    }
}

impl OnePoleSmoother {
    pub fn prepare(&mut self, sample_rate: f64, smoothing_time_ms: f32) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        self.set_smoothing_time_ms(smoothing_time_ms);
    }

    pub fn set_smoothing_time_ms(&mut self, smoothing_time_ms: f32) {
        if smoothing_time_ms <= 0.0 {
            self.alpha = 1.0;
            return;
        }
        let tau_samples = (smoothing_time_ms as f64 * 0.001) * self.sample_rate;
        self.alpha = (1.0 - (-1.0 / tau_samples).exp()) as f32;
    }

    pub fn reset(&mut self, initial_value: f32) {
        self.current = initial_value;
        self.target = initial_value;
    }

    #[inline]
    pub fn snap_to_target(&mut self) {
        self.current = self.target;
    }

    #[inline]
    pub fn set_target(&mut self, target: f32) {
        self.target = target;
    }

    #[inline]
    pub fn next(&mut self) -> f32 {
        self.current += self.alpha * (self.target - self.current);
        self.current
    }
}
