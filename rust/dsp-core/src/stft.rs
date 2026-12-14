use std::f32::consts::TAU;

pub const FFT_SIZE: usize = 512;
pub const HOP_SIZE: usize = FFT_SIZE / 4; // 128 samples (75% overlap, matches WebAudio quantum)
const MASK: usize = FFT_SIZE - 1;
const BINS: usize = FFT_SIZE / 2 + 1;
const COLA_SCALE: f32 = 2.0 / 3.0;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum SpectralMode {
    Bypass = 0,
    Gate = 1,
    Freeze = 2,
    Robotize = 3,
}

impl From<u8> for SpectralMode {
    fn from(v: u8) -> Self {
        match v % 4 {
            0 => Self::Bypass,
            1 => Self::Gate,
            2 => Self::Freeze,
            _ => Self::Robotize,
        }
    }
}

#[derive(Clone, Copy, Default)]
struct Complex {
    re: f32,
    im: f32,
}

impl Complex {
    #[inline]
    fn new(re: f32, im: f32) -> Self {
        Self { re, im }
    }
    #[inline]
    fn mag(self) -> f32 {
        self.re.hypot(self.im)
    }
    #[inline]
    fn conj(self) -> Self {
        Self { re: self.re, im: -self.im }
    }
    #[inline]
    fn add(self, o: Self) -> Self {
        Self { re: self.re + o.re, im: self.im + o.im }
    }
    #[inline]
    fn sub(self, o: Self) -> Self {
        Self { re: self.re - o.re, im: self.im - o.im }
    }
    #[inline]
    fn mul(self, o: Self) -> Self {
        Self {
            re: self.re * o.re - self.im * o.im,
            im: self.re * o.im + self.im * o.re,
        }
    }
}

/// Real-time safe, zero-allocation 75%-overlap Hann STFT processor.
pub struct StftProcessor {
    mode: SpectralMode,
    threshold: f32,
    mix: f32,
    has_frozen: bool,
    window: [f32; FFT_SIZE],
    in_ring: [f32; FFT_SIZE],
    out_accum: [f32; FFT_SIZE],
    frozen_mag: [f32; BINS],
    frozen_phase: [f32; BINS],
    fft_buf: [Complex; FFT_SIZE],
    in_write: usize,
    out_read: usize,
    hop_counter: usize,
}

impl Default for StftProcessor {
    fn default() -> Self {
        Self::new()
    }
}

impl StftProcessor {
    pub fn new() -> Self {
        let mut window = [0.0_f32; FFT_SIZE];
        for (i, w) in window.iter_mut().enumerate() {
            *w = 0.5 * (1.0 - (TAU * i as f32 / FFT_SIZE as f32).cos());
        }
        Self {
            mode: SpectralMode::Bypass,
            threshold: 0.25,
            mix: 1.0,
            has_frozen: false,
            window,
            in_ring: [0.0; FFT_SIZE],
            out_accum: [0.0; FFT_SIZE],
            frozen_mag: [0.0; BINS],
            frozen_phase: [0.0; BINS],
            fft_buf: [Complex::default(); FFT_SIZE],
            in_write: 0,
            out_read: 0,
            hop_counter: 0,
        }
    }

    pub fn reset(&mut self) {
        self.in_ring.fill(0.0);
        self.out_accum.fill(0.0);
        self.frozen_mag.fill(0.0);
        self.in_write = 0;
        self.out_read = 0;
        self.hop_counter = 0;
        self.has_frozen = false;
    }

    pub fn set_mode(&mut self, mode: SpectralMode) {
        if mode != SpectralMode::Freeze {
            self.has_frozen = false;
        }
        self.mode = mode;
    }

    pub fn set_threshold(&mut self, threshold: f32) {
        self.threshold = threshold.clamp(0.0, 1.0);
    }

    pub fn set_mix(&mut self, mix: f32) {
        self.mix = mix.clamp(0.0, 1.0);
    }

    #[inline]
    pub fn process_sample(&mut self, x: f32) -> f32 {
        self.in_ring[self.in_write] = x;
        self.in_write = (self.in_write + 1) & MASK;

        let wet = self.out_accum[self.out_read];
        self.out_accum[self.out_read] = 0.0;
        self.out_read = (self.out_read + 1) & MASK;

        self.hop_counter += 1;
        if self.hop_counter >= HOP_SIZE {
            self.hop_counter = 0;
            self.process_frame();
        }

        if self.mode == SpectralMode::Bypass {
            wet
        } else {
            x * (1.0 - self.mix) + wet * self.mix
        }
    }

    pub fn process_block(&mut self, buf: &mut [f32]) {
        for s in buf.iter_mut() {
            *s = self.process_sample(*s);
        }
    }

    fn fft(a: &mut [Complex; FFT_SIZE], inverse: bool) {
        let mut j = 0usize;
        for i in 1..FFT_SIZE {
            let mut bit = FFT_SIZE >> 1;
            while j & bit != 0 {
                j ^= bit;
                bit >>= 1;
            }
            j ^= bit;
            if i < j {
                a.swap(i, j);
            }
        }

        let mut len = 2;
        while len <= FFT_SIZE {
            let ang = (if inverse { TAU } else { -TAU }) / len as f32;
            let wlen = Complex::new(ang.cos(), ang.sin());
            let half = len / 2;
            let mut i = 0;
            while i < FFT_SIZE {
                let mut w = Complex::new(1.0, 0.0);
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
            let inv_n = 1.0 / FFT_SIZE as f32;
            for c in a.iter_mut() {
                c.re *= inv_n;
                c.im *= inv_n;
            }
        }
    }

    fn process_frame(&mut self) {
        for i in 0..FFT_SIZE {
            let idx = (self.in_write + i) & MASK;
            self.fft_buf[i] = Complex::new(self.in_ring[idx] * self.window[i], 0.0);
        }

        Self::fft(&mut self.fft_buf, false);

        match self.mode {
            SpectralMode::Bypass => {}
            SpectralMode::Gate => {
                let mag_thresh = self.threshold * 18.0;
                for k in 0..BINS {
                    if self.fft_buf[k].mag() < mag_thresh {
                        self.fft_buf[k].re *= 0.04;
                        self.fft_buf[k].im *= 0.04;
                        if k > 0 && k < FFT_SIZE / 2 {
                            self.fft_buf[FFT_SIZE - k] = self.fft_buf[k].conj();
                        }
                    }
                }
            }
            SpectralMode::Freeze => {
                if !self.has_frozen {
                    let mag_sum: f32 = (0..BINS).map(|k| self.fft_buf[k].mag()).sum();
                    if mag_sum > 2.0 {
                        for k in 0..BINS {
                            self.frozen_mag[k] = self.fft_buf[k].mag();
                            self.frozen_phase[k] = self.fft_buf[k].im.atan2(self.fft_buf[k].re);
                        }
                        self.has_frozen = true;
                    }
                }
                if self.has_frozen {
                    for k in 0..BINS {
                        self.frozen_phase[k] += (k as f32) * (std::f32::consts::FRAC_PI_2);
                        if self.frozen_phase[k] > std::f32::consts::PI {
                            self.frozen_phase[k] -= TAU;
                        }
                        let (s, c) = self.frozen_phase[k].sin_cos();
                        self.fft_buf[k] = Complex::new(self.frozen_mag[k] * c, self.frozen_mag[k] * s);
                        if k > 0 && k < FFT_SIZE / 2 {
                            self.fft_buf[FFT_SIZE - k] = self.fft_buf[k].conj();
                        }
                    }
                }
            }
            SpectralMode::Robotize => {
                for k in 0..BINS {
                    let mag = self.fft_buf[k].mag();
                    self.fft_buf[k] = Complex::new(mag, 0.0);
                    if k > 0 && k < FFT_SIZE / 2 {
                        self.fft_buf[FFT_SIZE - k] = self.fft_buf[k].conj();
                    }
                }
            }
        }

        Self::fft(&mut self.fft_buf, true);

        for i in 0..FFT_SIZE {
            let idx = (self.out_read + i) & MASK;
            self.out_accum[idx] += self.fft_buf[i].re * self.window[i] * COLA_SCALE;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stft_cola_perfect_reconstruction() {
        let mut stft = StftProcessor::new();
        stft.set_mode(SpectralMode::Bypass);

        let n = 2048;
        let input: Vec<f32> = (0..n)
            .map(|i| (TAU * 440.0 * i as f32 / 48_000.0).sin() * 0.7)
            .collect();
        let mut output = vec![0.0_f32; n];
        for i in 0..n {
            output[i] = stft.process_sample(input[i]);
        }

        // After initial FFT_SIZE latency, bypass should match input[i - FFT_SIZE]
        let mut max_err = 0.0_f32;
        for i in (FFT_SIZE + HOP_SIZE)..n {
            max_err = max_err.max((output[i] - input[i - FFT_SIZE]).abs());
        }
        assert!(max_err < 1e-4, "STFT COLA reconstruction error too high: {max_err}");
    }

    #[test]
    fn stft_spectral_freeze_sustains_after_silence() {
        let mut stft = StftProcessor::new();
        stft.set_mode(SpectralMode::Freeze);
        stft.set_mix(1.0);

        for i in 0..1024 {
            let x = (TAU * 330.0 * i as f32 / 48_000.0).sin();
            let _ = stft.process_sample(x);
        }
        // Now feed silence: frozen spectrum should still output sustained energy!
        let mut energy = 0.0_f32;
        for _ in 0..1024 {
            let y = stft.process_sample(0.0);
            assert!(y.is_finite());
            energy += y * y;
        }
        assert!(energy > 1.0, "Frozen STFT should sustain energy on silence, got {energy}");
    }
}
