use crate::graph::DspNode;

const LOOKAHEAD_SECONDS: f64 = 0.0015;

/// Feed-forward stereo compressor followed by a ~1.5 ms pre-allocated lookahead
/// brickwall limiter with optional external sidechain.
#[derive(Clone, Debug)]
pub struct LookaheadCompressorLimiter {
    sample_rate: f64,
    lookahead_samples: usize,
    // Pre-allocated lookahead audio ring buffer
    delay_l: Vec<f32>,
    delay_r: Vec<f32>,
    delay_mask: usize,
    write_idx: usize,
    // Pre-allocated O(1) monotonic sliding-maximum queue over lookahead window
    deque_idx: Vec<usize>,
    deque_peak: Vec<f32>,
    deque_mask: usize,
    deque_head: usize,
    deque_tail: usize,
    sample_counter: usize,
    // Compressor parameters & envelope state
    threshold_db: f32,
    ratio: f32,
    comp_attack_coeff: f32,
    comp_release_coeff: f32,
    comp_env: f32,
    // Limiter parameters & envelope state
    ceiling_db: f32,
    ceiling_lin: f32,
    lim_release_coeff: f32,
    lim_gain: f32,
}

impl Default for LookaheadCompressorLimiter {
    fn default() -> Self {
        Self::new()
    }
}

impl LookaheadCompressorLimiter {
    pub fn new() -> Self {
        let mut proc = Self {
            sample_rate: 48_000.0,
            lookahead_samples: 72,
            delay_l: Vec::new(),
            delay_r: Vec::new(),
            delay_mask: 0,
            write_idx: 0,
            deque_idx: Vec::new(),
            deque_peak: Vec::new(),
            deque_mask: 0,
            deque_head: 0,
            deque_tail: 0,
            sample_counter: 0,
            threshold_db: -12.0,
            ratio: 4.0,
            comp_attack_coeff: 0.99,
            comp_release_coeff: 0.999,
            comp_env: 0.0,
            ceiling_db: -0.3,
            ceiling_lin: 10.0_f32.powf(-0.3 / 20.0),
            lim_release_coeff: 0.999,
            lim_gain: 1.0,
        };
        proc.prepare(48_000.0);
        proc
    }

    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        self.lookahead_samples = ((self.sample_rate * LOOKAHEAD_SECONDS).round() as usize).max(1);
        let cap = (self.lookahead_samples + 8).next_power_of_two();
        if self.delay_l.len() < cap {
            self.delay_l.resize(cap, 0.0);
            self.delay_r.resize(cap, 0.0);
            self.deque_idx.resize(cap, 0);
            self.deque_peak.resize(cap, 0.0);
        }
        self.delay_mask = self.delay_l.len() - 1;
        self.deque_mask = self.deque_idx.len() - 1;

        self.comp_attack_coeff = (-1.0 / (0.005 * self.sample_rate)).exp() as f32;
        self.comp_release_coeff = (-1.0 / (0.080 * self.sample_rate)).exp() as f32;
        self.lim_release_coeff = (-1.0 / (0.050 * self.sample_rate)).exp() as f32;
        self.reset();
    }

    pub fn reset(&mut self) {
        self.delay_l.fill(0.0);
        self.delay_r.fill(0.0);
        self.write_idx = 0;
        self.deque_head = 0;
        self.deque_tail = 0;
        self.sample_counter = 0;
        self.comp_env = 0.0;
        self.lim_gain = 1.0;
    }

    #[inline]
    pub fn set_threshold_db(&mut self, thresh_db: f32) {
        self.threshold_db = thresh_db.clamp(-60.0, 0.0);
    }

    #[inline]
    pub fn threshold_db(&self) -> f32 {
        self.threshold_db
    }

    #[inline]
    pub fn set_ratio(&mut self, ratio: f32) {
        self.ratio = ratio.clamp(1.0, 20.0);
    }

    #[inline]
    pub fn ratio(&self) -> f32 {
        self.ratio
    }

    #[inline]
    pub fn set_ceiling_db(&mut self, ceiling_db: f32) {
        self.ceiling_db = ceiling_db.clamp(-24.0, 0.0);
        self.ceiling_lin = 10.0_f32.powf(self.ceiling_db / 20.0);
    }

    #[inline]
    pub fn ceiling_db(&self) -> f32 {
        self.ceiling_db
    }

    #[inline]
    pub fn latency_samples(&self) -> usize {
        self.lookahead_samples
    }

    #[inline]
    pub fn tail_samples(&self) -> usize {
        self.lookahead_samples
    }

    #[inline]
    pub fn process_sample_stereo_sidechain(
        &mut self,
        in_l: f32,
        in_r: f32,
        sc_l: f32,
        sc_r: f32,
    ) -> (f32, f32) {
        // 1. Feed-forward stereo compressor driven by sidechain (or main input)
        let det = sc_l.abs().max(sc_r.abs());
        if det > self.comp_env {
            self.comp_env = self.comp_attack_coeff * self.comp_env + (1.0 - self.comp_attack_coeff) * det;
        } else {
            self.comp_env =
                self.comp_release_coeff * self.comp_env + (1.0 - self.comp_release_coeff) * det;
        }

        let comp_gain = if self.comp_env > 1e-8 && self.ratio > 1.0001 {
            let env_db = 20.0 * self.comp_env.log10();
            if env_db > self.threshold_db {
                let over_db = env_db - self.threshold_db;
                let gr_db = over_db * (1.0 - 1.0 / self.ratio);
                10.0_f32.powf(-gr_db / 20.0)
            } else {
                1.0
            }
        } else {
            1.0
        };

        let comp_l = in_l * comp_gain;
        let comp_r = in_r * comp_gain;

        // 2. Push compressed audio into ~1.5 ms lookahead buffer & read delayed audio
        let read_idx = self.write_idx.wrapping_sub(self.lookahead_samples) & self.delay_mask;
        let delayed_l = self.delay_l[read_idx];
        let delayed_r = self.delay_r[read_idx];
        self.delay_l[self.write_idx] = comp_l;
        self.delay_r[self.write_idx] = comp_r;
        self.write_idx = (self.write_idx + 1) & self.delay_mask;

        // 3. O(1) sliding window peak detector across the lookahead window
        let cur_peak = comp_l.abs().max(comp_r.abs());
        while self.deque_head != self.deque_tail {
            let oldest_pos = self.deque_idx[self.deque_head & self.deque_mask];
            if self.sample_counter.wrapping_sub(oldest_pos) > self.lookahead_samples {
                self.deque_head = self.deque_head.wrapping_add(1);
            } else {
                break;
            }
        }
        while self.deque_head != self.deque_tail {
            let back = self.deque_tail.wrapping_sub(1) & self.deque_mask;
            if self.deque_peak[back] <= cur_peak {
                self.deque_tail = self.deque_tail.wrapping_sub(1);
            } else {
                break;
            }
        }
        let push_slot = self.deque_tail & self.deque_mask;
        self.deque_idx[push_slot] = self.sample_counter;
        self.deque_peak[push_slot] = cur_peak;
        self.deque_tail = self.deque_tail.wrapping_add(1);
        self.sample_counter = self.sample_counter.wrapping_add(1);

        let window_peak = self.deque_peak[self.deque_head & self.deque_mask];
        let target_gain = if window_peak > self.ceiling_lin {
            self.ceiling_lin / window_peak
        } else {
            1.0
        };

        if target_gain < self.lim_gain {
            let step = (1.0 / (self.lookahead_samples as f32)).clamp(0.001, 1.0);
            self.lim_gain = (self.lim_gain - (1.0 - target_gain) * step).max(target_gain);
        } else {
            self.lim_gain =
                self.lim_release_coeff * self.lim_gain + (1.0 - self.lim_release_coeff) * target_gain;
        }

        // Brickwall guarantee on delayed sample exiting lookahead line
        let delayed_peak = delayed_l.abs().max(delayed_r.abs());
        let max_safe_gain = if delayed_peak > self.ceiling_lin {
            self.ceiling_lin / delayed_peak
        } else {
            1.0
        };
        let g = self.lim_gain.min(max_safe_gain);
        (delayed_l * g, delayed_r * g)
    }

    #[inline]
    pub fn process_sample_stereo(&mut self, in_l: f32, in_r: f32) -> (f32, f32) {
        self.process_sample_stereo_sidechain(in_l, in_r, in_l, in_r)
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

    pub fn process_stereo_sidechain(
        &mut self,
        in_l: &[f32],
        in_r: &[f32],
        sc_l: &[f32],
        sc_r: &[f32],
        out_l: &mut [f32],
        out_r: &mut [f32],
    ) {
        let frames = in_l
            .len()
            .min(in_r.len())
            .min(sc_l.len())
            .min(sc_r.len())
            .min(out_l.len())
            .min(out_r.len());
        for i in 0..frames {
            let (l, r) = self.process_sample_stereo_sidechain(in_l[i], in_r[i], sc_l[i], sc_r[i]);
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

impl DspNode for LookaheadCompressorLimiter {
    #[inline]
    fn prepare(&mut self, sr: f64) {
        LookaheadCompressorLimiter::prepare(self, sr);
    }

    #[inline]
    fn reset(&mut self) {
        LookaheadCompressorLimiter::reset(self);
    }

    #[inline]
    fn process_block(&mut self, buf: &mut [f32]) {
        for s in buf.iter_mut() {
            let (l, _) = self.process_sample_stereo(*s, *s);
            *s = l;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::f32::consts::TAU;

    #[test]
    fn limiter_enforces_strict_brickwall_ceiling_and_reports_latency() {
        let mut dyn_fx = LookaheadCompressorLimiter::new();
        dyn_fx.prepare(48_000.0);
        dyn_fx.set_threshold_db(-12.0);
        dyn_fx.set_ratio(4.0);
        dyn_fx.set_ceiling_db(-3.0);
        let ceiling_lin = 10.0_f32.powf(-3.0 / 20.0);
        assert_eq!(dyn_fx.latency_samples(), 72);

        let mut peak = 0.0_f32;
        for i in 0..4096 {
            let burst = if (200..600).contains(&i) { 3.5 } else { 0.4 };
            let x = (TAU * 330.0 * i as f32 / 48_000.0).sin() * burst;
            let (l, r) = dyn_fx.process_sample_stereo(x, -x);
            assert!(l.is_finite() && r.is_finite());
            peak = peak.max(l.abs()).max(r.abs());
        }
        assert!(
            peak <= ceiling_lin + 1e-5,
            "brickwall ceiling violated: peak={peak}, ceiling={ceiling_lin}"
        );
        assert!(peak > ceiling_lin * 0.85, "expected hot signal near ceiling, peak={peak}");
    }

    #[test]
    fn external_sidechain_ducks_main_signal() {
        let mut no_sc = LookaheadCompressorLimiter::new();
        let mut with_sc = LookaheadCompressorLimiter::new();
        no_sc.prepare(48_000.0);
        with_sc.prepare(48_000.0);
        no_sc.set_threshold_db(-18.0);
        no_sc.set_ratio(8.0);
        with_sc.set_threshold_db(-18.0);
        with_sc.set_ratio(8.0);

        let mut rms_no_sc = 0.0_f64;
        let mut rms_sc = 0.0_f64;
        for i in 0..2048 {
            let main_sig = (TAU * 440.0 * i as f32 / 48_000.0).sin() * 0.1; // -20 dB (below threshold)
            let kick_sc = 0.9; // loud sidechain above -18 dB threshold
            let (l1, _) = no_sc.process_sample_stereo_sidechain(main_sig, main_sig, 0.0, 0.0);
            let (l2, _) = with_sc.process_sample_stereo_sidechain(main_sig, main_sig, kick_sc, kick_sc);
            rms_no_sc += (l1 as f64) * (l1 as f64);
            rms_sc += (l2 as f64) * (l2 as f64);
        }
        assert!(rms_sc < rms_no_sc * 0.4, "expected sidechain ducking: sc={rms_sc} vs {rms_no_sc}");
    }
}
