use std::f64::consts::TAU;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum Waveform {
    Sine = 0,
    Saw = 1,
    Square = 2,
}

impl From<u8> for Waveform {
    fn from(v: u8) -> Self {
        match v % 3 {
            0 => Self::Sine,
            1 => Self::Saw,
            _ => Self::Square,
        }
    }
}

#[derive(Clone, Debug)]
pub struct PolyBlepOscillator {
    sample_rate: f64,
    frequency: f64,
    phase: f64,
    phase_inc: f64,
    waveform: Waveform,
}

impl Default for PolyBlepOscillator {
    fn default() -> Self {
        Self {
            sample_rate: 48_000.0,
            frequency: 440.0,
            phase: 0.0,
            phase_inc: 440.0 / 48_000.0,
            waveform: Waveform::Saw,
        }
    }
}

impl PolyBlepOscillator {
    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        self.phase_inc = self.frequency / self.sample_rate;
    }

    pub fn reset(&mut self, phase: f64) {
        self.phase = phase - phase.floor();
    }

    #[inline]
    pub fn set_waveform(&mut self, wf: Waveform) {
        self.waveform = wf;
    }

    #[inline]
    pub fn set_frequency(&mut self, hz: f64) {
        self.frequency = hz.clamp(0.0, self.sample_rate * 0.49);
        self.phase_inc = self.frequency / self.sample_rate;
    }

    #[inline]
    fn poly_blep(t: f64, dt: f64) -> f64 {
        if dt <= 0.0 {
            return 0.0;
        }
        if t < dt {
            let u = t / dt;
            return u + u - u * u - 1.0;
        }
        if t > 1.0 - dt {
            let u = (t - 1.0) / dt;
            return u * u + u + u + 1.0;
        }
        0.0
    }

    #[inline]
    pub fn next(&mut self) -> f32 {
        let t = self.phase;
        let dt = self.phase_inc;

        let out = match self.waveform {
            Waveform::Sine => (TAU * t).sin() as f32,
            Waveform::Saw => {
                let raw = (2.0 * t - 1.0) - Self::poly_blep(t, dt);
                raw as f32
            }
            Waveform::Square => {
                let first_half = t < 0.5;
                let mut raw = if first_half { 1.0 } else { -1.0 };
                raw += Self::poly_blep(t, dt);
                let shifted = if first_half {
                    (t + 0.5).min(1.0_f64.next_down())
                } else {
                    t - 0.5
                };
                raw -= Self::poly_blep(shifted, dt);
                raw as f32
            }
        };

        self.phase += dt;
        if self.phase >= 1.0 {
            self.phase -= 1.0;
        }
        out
    }
}
