use crate::svf::{SvfMode, TptSvf};

#[derive(Clone, Debug, Default)]
pub struct OversampledSaturator {
    sample_rate: f64,
    aa_filter: TptSvf,
    prev_input: f32,
}

impl OversampledSaturator {
    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        self.aa_filter.prepare(self.sample_rate * 2.0);
        self.aa_filter.set_mode(SvfMode::Lowpass);
        self.aa_filter.set_params((self.sample_rate * 0.44) as f32, 0.7071);
        self.reset();
    }

    pub fn reset(&mut self) {
        self.aa_filter.reset();
        self.prev_input = 0.0;
    }

    #[inline]
    pub fn process_sample(&mut self, x: f32, drive: f32) -> f32 {
        let d = drive.clamp(1.0, 10.0);
        let norm = 1.0 / d.tanh();

        let mid = 0.5 * (self.prev_input + x);
        self.prev_input = x;

        let s0 = self.aa_filter.process_sample((mid * d).tanh() * norm);
        let s1 = self.aa_filter.process_sample((x * d).tanh() * norm);
        0.5 * (s0 + s1)
    }
}
