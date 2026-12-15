use crate::delay::FractionalDelayLine;

/// Physical-modeling Karplus-Strong plucked string synthesizer.
///
/// Uses a pre-allocated [`FractionalDelayLine`], deterministic xorshift32 noise-burst
/// excitation on [`pluck`](Self::pluck), and a one-pole lowpass damping filter in the
/// feedback loop. Performs zero heap allocations after [`prepare`](Self::prepare).
#[derive(Clone, Debug)]
pub struct KarplusStrongString {
    sample_rate: f64,
    delay: FractionalDelayLine,
    delay_samples: f32,
    decay: f32,
    damping: f32,
    lp_state: f32,
    rng_state: u32,
}

impl Default for KarplusStrongString {
    fn default() -> Self {
        Self {
            sample_rate: 48_000.0,
            delay: FractionalDelayLine::default(),
            delay_samples: 100.0,
            decay: 0.996,
            damping: 0.5,
            lp_state: 0.0,
            rng_state: 0x1234_5678,
        }
    }
}

impl KarplusStrongString {
    pub fn new() -> Self {
        Self::default()
    }

    /// Pre-allocates the internal delay line (supports pitches down to 20 Hz).
    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 {
            sample_rate
        } else {
            48_000.0
        };
        // 0.1 s covers down to 10 Hz with ample headroom for fractional interpolation
        self.delay.prepare(self.sample_rate, 0.1);
        self.reset();
    }

    pub fn reset(&mut self) {
        self.delay.reset();
        self.lp_state = 0.0;
        self.rng_state = 0x1234_5678;
    }

    /// Sets feedback decay factor in `[0.5, 0.9999]` (default `0.996`).
    #[inline]
    pub fn set_decay(&mut self, decay: f32) {
        self.decay = decay.clamp(0.5, 0.9999);
    }

    /// Sets one-pole lowpass damping coefficient in `[0.0, 0.95]` (default `0.5`).
    #[inline]
    pub fn set_damping(&mut self, damping: f32) {
        self.damping = damping.clamp(0.0, 0.95);
    }

    #[inline]
    fn next_noise(&mut self) -> f32 {
        // Deterministic xorshift32 PRNG mapped to [-1.0, 1.0]
        let mut x = self.rng_state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        self.rng_state = x;
        let norm = (x as f32) * (1.0 / u32::MAX as f32);
        norm * 2.0 - 1.0
    }

    #[inline]
    fn flush_denormal(x: f32) -> f32 {
        if x.abs() < 1.0e-20 {
            0.0
        } else {
            x
        }
    }

    /// Excites the string at `freq_hz` with a deterministic noise burst scaled by `velocity`.
    /// Performs zero heap allocations.
    pub fn pluck(&mut self, freq_hz: f32, velocity: f32) {
        let clamped_freq = freq_hz.clamp(20.0, (self.sample_rate * 0.45) as f32);
        let period = (self.sample_rate as f32 / clamped_freq).max(2.0);
        // Compensate for ~0.5-sample phase delay of the one-pole averaging filter
        self.delay_samples = (period - 0.5).max(1.0);
        let vel = velocity.clamp(0.0, 1.0);

        self.delay.reset();
        self.lp_state = 0.0;

        let fill_len = (period.ceil() as usize).max(2);
        for _ in 0..fill_len {
            let s = self.next_noise() * vel;
            self.delay.push(s);
        }
    }

    #[inline]
    pub fn process_sample(&mut self) -> f32 {
        let delayed = self.delay.read_samples(self.delay_samples);
        let filtered = (1.0 - self.damping) * delayed + self.damping * self.lp_state;
        self.lp_state = Self::flush_denormal(filtered);
        let feedback = Self::flush_denormal(filtered * self.decay);
        self.delay.push(feedback);
        filtered
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ks_pluck_produces_bounded_decaying_energy() {
        let mut ks = KarplusStrongString::new();
        ks.prepare(48_000.0);
        ks.pluck(220.0, 0.9);

        let mut early_energy = 0.0_f64;
        let mut late_energy = 0.0_f64;
        let mut peak = 0.0_f32;

        for i in 0..24_000 {
            let y = ks.process_sample();
            assert!(y.is_finite(), "non-finite output at sample {i}");
            assert!(y.abs() <= 1.05, "unbounded output {y} at sample {i}");
            peak = peak.max(y.abs());
            if i < 2048 {
                early_energy += (y as f64) * (y as f64);
            } else if i >= 20_000 {
                late_energy += (y as f64) * (y as f64);
            }
        }

        assert!(peak > 0.1, "expected audible pluck peak, got {peak}");
        assert!(
            early_energy > 1.0,
            "expected strong initial pluck energy, got {early_energy}"
        );
        assert!(
            late_energy < early_energy * 0.25,
            "expected natural string decay: early={early_energy}, late={late_energy}"
        );
    }

    #[test]
    fn ks_reset_silences_string() {
        let mut ks = KarplusStrongString::new();
        ks.prepare(48_000.0);
        ks.pluck(440.0, 0.8);
        for _ in 0..256 {
            let _ = ks.process_sample();
        }
        ks.reset();
        for _ in 0..256 {
            assert_eq!(ks.process_sample(), 0.0);
        }
    }
}
