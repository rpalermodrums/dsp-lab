use std::f64::consts::TAU;

#[derive(Clone, Debug)]
pub struct SineLfo {
    sample_rate: f64,
    rate_hz: f32,
    phase: f64,
    phase_inc: f64,
}

impl Default for SineLfo {
    fn default() -> Self {
        Self {
            sample_rate: 48_000.0,
            rate_hz: 1.5,
            phase: 0.0,
            phase_inc: 1.5 / 48_000.0,
        }
    }
}

impl SineLfo {
    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        self.phase_inc = self.rate_hz as f64 / self.sample_rate;
    }

    pub fn reset(&mut self) {
        self.phase = 0.0;
    }

    #[inline]
    pub fn set_rate_hz(&mut self, hz: f32) {
        self.rate_hz = hz.clamp(0.05, 25.0);
        self.phase_inc = self.rate_hz as f64 / self.sample_rate;
    }

    #[inline]
    pub fn next(&mut self) -> f32 {
        let out = (TAU * self.phase).sin() as f32;
        self.phase += self.phase_inc;
        if self.phase >= 1.0 {
            self.phase -= 1.0;
        }
        out
    }
}
