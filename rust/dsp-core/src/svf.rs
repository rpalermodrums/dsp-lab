use std::f32::consts::PI;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum SvfMode {
    Lowpass = 0,
    Highpass = 1,
    Bandpass = 2,
    Notch = 3,
}

#[derive(Clone, Debug)]
pub struct TptSvf {
    sample_rate: f64,
    cutoff_hz: f32,
    q: f32,
    mode: SvfMode,
    k: f32,
    a1: f32,
    a2: f32,
    a3: f32,
    ic1eq: f32,
    ic2eq: f32,
}

impl Default for TptSvf {
    fn default() -> Self {
        let mut s = Self {
            sample_rate: 48_000.0,
            cutoff_hz: 1200.0,
            q: 0.7071,
            mode: SvfMode::Lowpass,
            k: 1.4142,
            a1: 0.0,
            a2: 0.0,
            a3: 0.0,
            ic1eq: 0.0,
            ic2eq: 0.0,
        };
        s.update_coefficients();
        s
    }
}

impl TptSvf {
    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        self.update_coefficients();
    }

    pub fn reset(&mut self) {
        self.ic1eq = 0.0;
        self.ic2eq = 0.0;
    }

    #[inline]
    pub fn set_mode(&mut self, mode: SvfMode) {
        self.mode = mode;
    }

    #[inline]
    pub fn set_params(&mut self, cutoff_hz: f32, resonance_q: f32) {
        self.cutoff_hz = cutoff_hz.clamp(20.0, (self.sample_rate * 0.48) as f32);
        self.q = resonance_q.clamp(0.5, 18.0);
        self.update_coefficients();
    }

    #[inline]
    fn flush_denormal(x: f32) -> f32 {
        if x.abs() < 1.0e-20 { 0.0 } else { x }
    }

    #[inline]
    fn update_coefficients(&mut self) {
        let g = (PI * self.cutoff_hz / self.sample_rate as f32).tan();
        self.k = 1.0 / self.q;
        self.a1 = 1.0 / (1.0 + g * (g + self.k));
        self.a2 = g * self.a1;
        self.a3 = g * self.a2;
    }

    #[inline]
    pub fn process_sample(&mut self, v0: f32) -> f32 {
        let v3 = v0 - self.ic2eq;
        let v1 = self.a1 * self.ic1eq + self.a2 * v3;
        let v2 = self.ic2eq + self.a2 * self.ic1eq + self.a3 * v3;

        self.ic1eq = Self::flush_denormal(2.0 * v1 - self.ic1eq);
        self.ic2eq = Self::flush_denormal(2.0 * v2 - self.ic2eq);

        match self.mode {
            SvfMode::Lowpass => v2,
            SvfMode::Bandpass => v1,
            SvfMode::Highpass => v0 - self.k * v1 - v2,
            SvfMode::Notch => v0 - self.k * v1,
        }
    }
}
