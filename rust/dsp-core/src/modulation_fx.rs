use std::f64::consts::{PI, TAU};

use crate::delay::FractionalDelayLine;
use crate::graph::DspNode;

/// Quadrature-LFO stereo fractional-delay chorus (`sin` on Left, `cos` on Right).
#[derive(Clone, Debug)]
pub struct StereoChorus {
    sample_rate: f64,
    delay_l: FractionalDelayLine,
    delay_r: FractionalDelayLine,
    phase: f64,
    rate_hz: f32,
    base_delay_ms: f32,
    depth_ms: f32,
    feedback: f32,
    mix: f32,
}

impl Default for StereoChorus {
    fn default() -> Self {
        Self::new()
    }
}

impl StereoChorus {
    pub fn new() -> Self {
        let mut c = Self {
            sample_rate: 48_000.0,
            delay_l: FractionalDelayLine::default(),
            delay_r: FractionalDelayLine::default(),
            phase: 0.0,
            rate_hz: 0.85,
            base_delay_ms: 12.0,
            depth_ms: 3.5,
            feedback: 0.15,
            mix: 0.25,
        };
        c.prepare(48_000.0);
        c
    }

    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        self.delay_l.prepare(self.sample_rate, 0.06);
        self.delay_r.prepare(self.sample_rate, 0.06);
        self.phase = 0.0;
    }

    pub fn reset(&mut self) {
        self.delay_l.reset();
        self.delay_r.reset();
        self.phase = 0.0;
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
    pub fn set_rate_hz(&mut self, rate_hz: f32) {
        self.rate_hz = rate_hz.clamp(0.05, 12.0);
    }

    #[inline]
    pub fn set_depth_ms(&mut self, depth_ms: f32) {
        self.depth_ms = depth_ms.clamp(0.1, 15.0);
    }

    #[inline]
    pub fn set_base_delay_ms(&mut self, base_delay_ms: f32) {
        self.base_delay_ms = base_delay_ms.clamp(1.5, 35.0);
    }

    #[inline]
    pub fn set_feedback(&mut self, feedback: f32) {
        self.feedback = feedback.clamp(-0.75, 0.75);
    }

    #[inline]
    pub fn process_sample_stereo(&mut self, in_l: f32, in_r: f32) -> (f32, f32) {
        let angle = TAU * self.phase;
        let lfo_l = angle.sin() as f32;
        let lfo_r = angle.cos() as f32;

        self.phase += self.rate_hz as f64 / self.sample_rate;
        if self.phase >= 1.0 {
            self.phase -= 1.0;
        }

        let delay_l_sec = ((self.base_delay_ms + self.depth_ms * lfo_l).max(0.5)) * 0.001;
        let delay_r_sec = ((self.base_delay_ms + self.depth_ms * lfo_r).max(0.5)) * 0.001;

        let wet_l = self.delay_l.read_seconds(delay_l_sec);
        let wet_r = self.delay_r.read_seconds(delay_r_sec);

        self.delay_l.push(in_l + wet_l * self.feedback);
        self.delay_r.push(in_r + wet_r * self.feedback);

        let dry = 1.0 - self.mix;
        (
            in_l * dry + wet_l * self.mix,
            in_r * dry + wet_r * self.mix,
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

impl DspNode for StereoChorus {
    #[inline]
    fn prepare(&mut self, sr: f64) {
        StereoChorus::prepare(self, sr);
    }

    #[inline]
    fn reset(&mut self) {
        StereoChorus::reset(self);
    }

    #[inline]
    fn process_block(&mut self, buf: &mut [f32]) {
        for s in buf.iter_mut() {
            let (l, r) = self.process_sample_stereo(*s, *s);
            *s = 0.5 * (l + r);
        }
    }
}

const PHASER_STAGES: usize = 4;

/// 4-stage first-order allpass stereo phaser with quadrature LFO sweep and feedback.
#[derive(Clone, Debug)]
pub struct StereoPhaser {
    sample_rate: f64,
    state_l: [f32; PHASER_STAGES],
    state_r: [f32; PHASER_STAGES],
    fb_l: f32,
    fb_r: f32,
    phase: f64,
    rate_hz: f32,
    min_freq_hz: f32,
    max_freq_hz: f32,
    feedback: f32,
    mix: f32,
}

impl Default for StereoPhaser {
    fn default() -> Self {
        Self::new()
    }
}

impl StereoPhaser {
    pub fn new() -> Self {
        Self {
            sample_rate: 48_000.0,
            state_l: [0.0; PHASER_STAGES],
            state_r: [0.0; PHASER_STAGES],
            fb_l: 0.0,
            fb_r: 0.0,
            phase: 0.0,
            rate_hz: 0.45,
            min_freq_hz: 300.0,
            max_freq_hz: 2400.0,
            feedback: 0.4,
            mix: 0.20,
        }
    }

    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        self.reset();
    }

    pub fn reset(&mut self) {
        self.state_l = [0.0; PHASER_STAGES];
        self.state_r = [0.0; PHASER_STAGES];
        self.fb_l = 0.0;
        self.fb_r = 0.0;
        self.phase = 0.0;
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
    pub fn set_rate_hz(&mut self, rate_hz: f32) {
        self.rate_hz = rate_hz.clamp(0.05, 10.0);
    }

    #[inline]
    pub fn set_feedback(&mut self, feedback: f32) {
        self.feedback = feedback.clamp(-0.85, 0.85);
    }

    #[inline]
    pub fn set_range_hz(&mut self, min_hz: f32, max_hz: f32) {
        let nyq_limit = (self.sample_rate * 0.45) as f32;
        let lo = min_hz.clamp(40.0, nyq_limit);
        let hi = max_hz.clamp(lo + 10.0, nyq_limit);
        self.min_freq_hz = lo;
        self.max_freq_hz = hi;
    }

    #[inline]
    fn allpass_coeff(&self, freq_hz: f32) -> f32 {
        let nyq_limit = (self.sample_rate * 0.45) as f32;
        let f = freq_hz.clamp(20.0, nyq_limit) as f64;
        let t = (PI * f / self.sample_rate).tan();
        ((t - 1.0) / (t + 1.0)) as f32
    }

    #[inline]
    pub fn process_sample_stereo(&mut self, in_l: f32, in_r: f32) -> (f32, f32) {
        let angle = TAU * self.phase;
        let mod_l = 0.5 + 0.5 * (angle.sin() as f32);
        let mod_r = 0.5 + 0.5 * (angle.cos() as f32);

        self.phase += self.rate_hz as f64 / self.sample_rate;
        if self.phase >= 1.0 {
            self.phase -= 1.0;
        }

        let ratio = (self.max_freq_hz / self.min_freq_hz).max(1.01);
        let freq_l = self.min_freq_hz * ratio.powf(mod_l);
        let freq_r = self.min_freq_hz * ratio.powf(mod_r);
        let a_l = self.allpass_coeff(freq_l);
        let a_r = self.allpass_coeff(freq_r);

        let mut xl = in_l + self.fb_l * self.feedback;
        let mut xr = in_r + self.fb_r * self.feedback;

        for stage in 0..PHASER_STAGES {
            let yl = a_l * xl + self.state_l[stage];
            self.state_l[stage] = xl - a_l * yl;
            xl = yl;

            let yr = a_r * xr + self.state_r[stage];
            self.state_r[stage] = xr - a_r * yr;
            xr = yr;
        }

        self.fb_l = xl.clamp(-4.0, 4.0);
        self.fb_r = xr.clamp(-4.0, 4.0);

        let dry = 1.0 - self.mix;
        (in_l * dry + xl * self.mix, in_r * dry + xr * self.mix)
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

impl DspNode for StereoPhaser {
    #[inline]
    fn prepare(&mut self, sr: f64) {
        StereoPhaser::prepare(self, sr);
    }

    #[inline]
    fn reset(&mut self) {
        StereoPhaser::reset(self);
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
    use std::f32::consts::TAU as TAU32;

    #[test]
    fn chorus_creates_quadrature_stereo_width() {
        let mut chorus = StereoChorus::new();
        chorus.prepare(48_000.0);
        chorus.set_mix(0.5);

        let mut diff_energy = 0.0_f64;
        for i in 0..4096 {
            let x = (TAU32 * 220.0 * i as f32 / 48_000.0).sin() * 0.7;
            let (l, r) = chorus.process_sample_stereo(x, x);
            assert!(l.is_finite() && r.is_finite());
            let d = (l - r) as f64;
            diff_energy += d * d;
        }
        assert!(diff_energy > 0.1, "expected quadrature stereo chorus spread, diff={diff_energy}");
    }

    #[test]
    fn phaser_notches_and_stays_bounded() {
        let mut phaser = StereoPhaser::new();
        phaser.prepare(48_000.0);
        phaser.set_mix(0.5);
        phaser.set_feedback(0.6);

        let mut diff_from_dry = 0.0_f64;
        for i in 0..4096 {
            let x = (TAU32 * 800.0 * i as f32 / 48_000.0).sin() * 0.6;
            let (l, r) = phaser.process_sample_stereo(x, x);
            assert!(l.is_finite() && r.is_finite() && l.abs() < 3.0 && r.abs() < 3.0);
            let d = (l - x) as f64;
            diff_from_dry += d * d;
        }
        assert!(diff_from_dry > 0.1, "expected phaser modulation vs dry, diff={diff_from_dry}");
    }
}
