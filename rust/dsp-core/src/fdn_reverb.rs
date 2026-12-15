use crate::graph::DspNode;

const NUM_LINES: usize = 8;
const BASE_PRIME_DELAYS_48K: [usize; NUM_LINES] = [1151, 1361, 1597, 1877, 2179, 2557, 2999, 3517];

#[inline]
fn gcd(mut a: usize, mut b: usize) -> usize {
    while b != 0 {
        let t = a % b;
        a = b;
        b = t;
    }
    a
}

#[derive(Clone, Debug)]
struct FixedIntDelay {
    buf: Vec<f32>,
    mask: usize,
    write_idx: usize,
    delay_samples: usize,
}

impl Default for FixedIntDelay {
    fn default() -> Self {
        Self {
            buf: Vec::new(),
            mask: 0,
            write_idx: 0,
            delay_samples: 1,
        }
    }
}

impl FixedIntDelay {
    fn prepare(&mut self, max_samples: usize, delay_samples: usize) {
        let cap = (max_samples.max(delay_samples) + 4).next_power_of_two();
        if self.buf.len() < cap {
            self.buf.resize(cap, 0.0);
        }
        self.buf.fill(0.0);
        self.mask = self.buf.len() - 1;
        self.write_idx = 0;
        self.delay_samples = delay_samples.clamp(1, self.buf.len() - 2);
    }

    #[inline]
    fn set_delay_samples(&mut self, delay_samples: usize) {
        if self.buf.len() >= 2 {
            self.delay_samples = delay_samples.clamp(0, self.buf.len() - 2);
        }
    }

    fn reset(&mut self) {
        self.buf.fill(0.0);
        self.write_idx = 0;
    }

    #[inline]
    fn read(&self) -> f32 {
        if self.buf.is_empty() {
            return 0.0;
        }
        let idx = self.write_idx.wrapping_sub(self.delay_samples) & self.mask;
        self.buf[idx]
    }

    #[inline]
    fn push(&mut self, x: f32) {
        if self.buf.is_empty() {
            return;
        }
        self.buf[self.write_idx] = x;
        self.write_idx = (self.write_idx + 1) & self.mask;
    }

    #[inline]
    fn read_and_push(&mut self, x: f32) -> f32 {
        if self.buf.is_empty() {
            return x;
        }
        if self.delay_samples == 0 {
            self.push(x);
            return x;
        }
        let y = self.read();
        self.push(x);
        y
    }
}

/// 8x8 Householder (`H = I - (2/8) * 1 * 1^T`) Feedback Delay Network stereo reverb
/// with 8 mutually coprime pre-allocated delay lines, one-pole high-frequency damping,
/// pre-delay, decay feedback, and mid/side stereo spread.
#[derive(Clone, Debug)]
pub struct FdnReverb8 {
    sample_rate: f64,
    predelay_l: FixedIntDelay,
    predelay_r: FixedIntDelay,
    lines: [FixedIntDelay; NUM_LINES],
    damp_state: [f32; NUM_LINES],
    delay_lengths: [usize; NUM_LINES],
    mix: f32,
    decay: f32,
    damping: f32,
    predelay_ms: f32,
    stereo_spread: f32,
}

impl Default for FdnReverb8 {
    fn default() -> Self {
        Self::new()
    }
}

impl FdnReverb8 {
    pub fn new() -> Self {
        let mut rev = Self {
            sample_rate: 48_000.0,
            predelay_l: FixedIntDelay::default(),
            predelay_r: FixedIntDelay::default(),
            lines: std::array::from_fn(|_| FixedIntDelay::default()),
            damp_state: [0.0; NUM_LINES],
            delay_lengths: BASE_PRIME_DELAYS_48K,
            mix: 0.25,
            decay: 0.82,
            damping: 0.35,
            predelay_ms: 12.0,
            stereo_spread: 1.0,
        };
        rev.prepare(48_000.0);
        rev
    }

    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        let scale = self.sample_rate / 48_000.0;

        let max_predelay = (self.sample_rate * 0.12).ceil() as usize + 4;
        let predelay_samples = ((self.predelay_ms as f64 * 0.001) * self.sample_rate).round() as usize;
        self.predelay_l.prepare(max_predelay, predelay_samples);
        self.predelay_r.prepare(max_predelay, predelay_samples);

        // Scale the 8 base primes and enforce strict pairwise coprimality.
        for i in 0..NUM_LINES {
            let mut candidate = ((BASE_PRIME_DELAYS_48K[i] as f64 * scale).round() as usize).max(17);
            if candidate % 2 == 0 {
                candidate += 1;
            }
            loop {
                let mut coprime = true;
                for j in 0..i {
                    if gcd(candidate, self.delay_lengths[j]) != 1 {
                        coprime = false;
                        break;
                    }
                }
                if coprime {
                    break;
                }
                candidate += 2;
            }
            self.delay_lengths[i] = candidate;
            self.lines[i].prepare(candidate + 8, candidate);
        }
        self.damp_state = [0.0; NUM_LINES];
    }

    pub fn reset(&mut self) {
        self.predelay_l.reset();
        self.predelay_r.reset();
        for line in &mut self.lines {
            line.reset();
        }
        self.damp_state = [0.0; NUM_LINES];
    }

    #[inline]
    pub fn set_mix(&mut self, mix: f32) {
        self.mix = mix.clamp(0.0, 1.0);
    }

    #[inline]
    pub fn mix(&self) -> f32 {
        self.mix
    }

    #[inline]
    pub fn set_decay(&mut self, decay: f32) {
        self.decay = decay.clamp(0.0, 0.96);
    }

    #[inline]
    pub fn decay(&self) -> f32 {
        self.decay
    }

    #[inline]
    pub fn set_damping(&mut self, damping: f32) {
        self.damping = damping.clamp(0.0, 0.95);
    }

    #[inline]
    pub fn damping(&self) -> f32 {
        self.damping
    }

    #[inline]
    pub fn set_predelay_ms(&mut self, predelay_ms: f32) {
        self.predelay_ms = predelay_ms.clamp(0.0, 100.0);
        let samples = ((self.predelay_ms as f64 * 0.001) * self.sample_rate).round() as usize;
        self.predelay_l.set_delay_samples(samples);
        self.predelay_r.set_delay_samples(samples);
    }

    #[inline]
    pub fn set_stereo_spread(&mut self, spread: f32) {
        self.stereo_spread = spread.clamp(0.0, 1.0);
    }

    /// Estimated RT60 tail length in samples based on longest delay line and decay feedback.
    #[inline]
    pub fn tail_samples(&self) -> usize {
        let predelay = ((self.predelay_ms as f64 * 0.001) * self.sample_rate).round() as usize;
        if self.mix <= 1e-6 || self.decay <= 1e-4 {
            return predelay;
        }
        let max_line = self.delay_lengths[NUM_LINES - 1] as f64;
        // 60 dB decay -> g^k = 10^-3 => k = -3 / log10(g)
        let loops_for_rt60 = (-3.0 / (self.decay as f64).log10()).clamp(1.0, 400.0);
        let max_tail = (self.sample_rate * 12.0) as usize;
        (predelay + (max_line * loops_for_rt60).ceil() as usize).min(max_tail)
    }

    #[inline]
    pub fn process_sample_stereo(&mut self, in_l: f32, in_r: f32) -> (f32, f32) {
        let pre_l = self.predelay_l.read_and_push(in_l);
        let pre_r = self.predelay_r.read_and_push(in_r);

        let damp = self.damping;
        let mut damped = [0.0_f32; NUM_LINES];
        let mut sum_all = 0.0_f32;
        for i in 0..NUM_LINES {
            let y = self.lines[i].read();
            let lp = y * (1.0 - damp) + self.damp_state[i] * damp;
            self.damp_state[i] = lp;
            damped[i] = lp;
            sum_all += lp;
        }

        // 8x8 Householder reflection: H * x = x - (2 / 8) * (1^T x) * 1
        let householder_term = 0.25 * sum_all;
        let fb = self.decay;

        // Decorrelated input distribution into all 8 modes
        const IN_GAIN: f32 = 0.35;
        let inj = [
            pre_l * IN_GAIN,
            pre_r * IN_GAIN,
            -pre_l * IN_GAIN,
            -pre_r * IN_GAIN,
            (pre_l + pre_r) * (0.5 * IN_GAIN),
            (pre_r - pre_l) * (0.5 * IN_GAIN),
            (pre_l - pre_r) * (0.5 * IN_GAIN),
            -(pre_l + pre_r) * (0.5 * IN_GAIN),
        ];

        for i in 0..NUM_LINES {
            let scattered = damped[i] - householder_term;
            self.lines[i].push(inj[i] + scattered * fb);
        }

        let raw_l = (damped[0] - damped[2] + damped[4] - damped[6]) * 0.5;
        let raw_r = (damped[1] - damped[3] + damped[5] - damped[7]) * 0.5;

        let mid = 0.5 * (raw_l + raw_r);
        let side = 0.5 * (raw_l - raw_r) * self.stereo_spread;
        let wet_l = mid + side;
        let wet_r = mid - side;

        let dry_gain = 1.0 - self.mix;
        (
            in_l * dry_gain + wet_l * self.mix,
            in_r * dry_gain + wet_r * self.mix,
        )
    }

    pub fn process_stereo(
        &mut self,
        in_l: &[f32],
        in_r: &[f32],
        out_l: &mut [f32],
        out_r: &mut [f32],
    ) {
        let frames = in_l.len().min(in_r.len()).min(out_l.len()).min(out_r.len());
        for i in 0..frames {
            let (l, r) = self.process_sample_stereo(in_l[i], in_r[i]);
            out_l[i] = l;
            out_r[i] = r;
        }
    }

    pub fn process_stereo_in_place(&mut self, buf_l: &mut [f32], buf_r: &mut [f32]) {
        let frames = buf_l.len().min(buf_r.len());
        for i in 0..frames {
            let (l, r) = self.process_sample_stereo(buf_l[i], buf_r[i]);
            buf_l[i] = l;
            buf_r[i] = r;
        }
    }
}

impl DspNode for FdnReverb8 {
    #[inline]
    fn prepare(&mut self, sr: f64) {
        FdnReverb8::prepare(self, sr);
    }

    #[inline]
    fn reset(&mut self) {
        FdnReverb8::reset(self);
    }

    #[inline]
    fn process_block(&mut self, buf: &mut [f32]) {
        for s in buf.iter_mut() {
            let (l, r) = self.process_sample_stereo(*s, *s);
            *s = 0.5 * (l + r);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fdn_delays_are_pairwise_coprime_across_sample_rates() {
        let mut rev = FdnReverb8::new();
        for sr in [44_100.0, 48_000.0, 88_200.0, 96_000.0] {
            rev.prepare(sr);
            for i in 0..NUM_LINES {
                for j in (i + 1)..NUM_LINES {
                    assert_eq!(
                        gcd(rev.delay_lengths[i], rev.delay_lengths[j]),
                        1,
                        "non-coprime delay lines at sr={sr}: {} and {}",
                        rev.delay_lengths[i],
                        rev.delay_lengths[j]
                    );
                }
            }
        }
    }

    #[test]
    fn fdn_reverb_sustains_and_decays_cleanly() {
        let mut rev = FdnReverb8::new();
        rev.prepare(48_000.0);
        rev.set_mix(1.0);
        rev.set_decay(0.85);
        rev.set_damping(0.3);
        rev.set_predelay_ms(5.0);
        assert!(rev.tail_samples() > 4_800);

        // Excite with short stereo burst
        for i in 0..512 {
            let s = if i % 7 == 0 { 0.8 } else { -0.3 };
            let (l, r) = rev.process_sample_stereo(s, -s * 0.7);
            assert!(l.is_finite() && r.is_finite());
        }

        let mut early_energy = 0.0_f64;
        for _ in 0..4096 {
            let (l, r) = rev.process_sample_stereo(0.0, 0.0);
            assert!(l.is_finite() && r.is_finite());
            early_energy += (l as f64) * (l as f64) + (r as f64) * (r as f64);
        }

        // Advance further into late tail
        for _ in 0..24_000 {
            let _ = rev.process_sample_stereo(0.0, 0.0);
        }
        let mut late_energy = 0.0_f64;
        for _ in 0..4096 {
            let (l, r) = rev.process_sample_stereo(0.0, 0.0);
            assert!(l.is_finite() && r.is_finite());
            late_energy += (l as f64) * (l as f64) + (r as f64) * (r as f64);
        }

        assert!(early_energy > 1e-2, "expected audible reverb tail, early_energy={early_energy}");
        assert!(
            late_energy < early_energy * 0.25,
            "expected reverb decay over time: early={early_energy}, late={late_energy}"
        );
    }
}
