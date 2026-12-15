use crate::dynamics_fx::LookaheadCompressorLimiter;
use crate::fdn_reverb::FdnReverb8;
use crate::modulation_fx::{StereoChorus, StereoPhaser};

pub const FX_BYPASS_CHORUS: u32 = 1 << 0;
pub const FX_BYPASS_PHASER: u32 = 1 << 1;
pub const FX_BYPASS_COMP_LIMITER: u32 = 1 << 2;
pub const FX_BYPASS_FDN_REVERB: u32 = 1 << 3;

/// 2-in / 2-out stereo multi-effect chain:
/// `StereoChorus -> StereoPhaser -> LookaheadCompressorLimiter -> FdnReverb8`.
#[derive(Clone, Debug)]
pub struct DspEffectProcessor {
    sample_rate: f64,
    bypass_mask: u32,
    chorus: StereoChorus,
    phaser: StereoPhaser,
    dynamics: LookaheadCompressorLimiter,
    reverb: FdnReverb8,
}

impl Default for DspEffectProcessor {
    fn default() -> Self {
        Self::new()
    }
}

impl DspEffectProcessor {
    pub fn new() -> Self {
        let mut fx = Self {
            sample_rate: 48_000.0,
            bypass_mask: 0,
            chorus: StereoChorus::new(),
            phaser: StereoPhaser::new(),
            dynamics: LookaheadCompressorLimiter::new(),
            reverb: FdnReverb8::new(),
        };
        fx.prepare(48_000.0, 512);
        fx
    }

    pub fn prepare(&mut self, sample_rate: f64, _max_block_size: usize) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        self.chorus.prepare(self.sample_rate);
        self.phaser.prepare(self.sample_rate);
        self.dynamics.prepare(self.sample_rate);
        self.reverb.prepare(self.sample_rate);
    }

    pub fn reset(&mut self) {
        self.chorus.reset();
        self.phaser.reset();
        self.dynamics.reset();
        self.reverb.reset();
    }

    /// Sets dynamic stage-bypass bitmask (`Gate E7`):
    /// - `bit 0` (`1`): `StereoChorus`
    /// - `bit 1` (`2`): `StereoPhaser`
    /// - `bit 2` (`4`): `LookaheadCompressorLimiter` (drops `latency_samples()` to `0`)
    /// - `bit 3` (`8`): `FdnReverb8` (excludes FDN tail from `tail_samples()`)
    #[inline]
    pub fn set_bypass_mask(&mut self, mask: u32) {
        let newly_bypassed = mask & !self.bypass_mask;
        if (newly_bypassed & FX_BYPASS_CHORUS) != 0 {
            self.chorus.reset();
        }
        if (newly_bypassed & FX_BYPASS_PHASER) != 0 {
            self.phaser.reset();
        }
        if (newly_bypassed & FX_BYPASS_COMP_LIMITER) != 0 {
            self.dynamics.reset();
        }
        if (newly_bypassed & FX_BYPASS_FDN_REVERB) != 0 {
            self.reverb.reset();
        }
        self.bypass_mask = mask;
    }

    #[inline]
    pub fn get_bypass_mask(&self) -> u32 {
        self.bypass_mask
    }

    /// Parameter mapping matching C ABI (`dsplab_fx_set_param`):
    /// - `0` = `chorus_mix`
    /// - `1` = `phaser_mix`
    /// - `2` = `comp_thresh_db`
    /// - `3` = `comp_ratio`
    /// - `4` = `limiter_ceiling_db`
    /// - `5` = `reverb_mix`
    /// - `6` = `reverb_decay`
    /// - `7` = `reverb_damping`
    pub fn set_param(&mut self, param_id: u32, value: f32) {
        match param_id {
            0 => self.chorus.set_mix(value),
            1 => self.phaser.set_mix(value),
            2 => self.dynamics.set_threshold_db(value),
            3 => self.dynamics.set_ratio(value),
            4 => self.dynamics.set_ceiling_db(value),
            5 => self.reverb.set_mix(value),
            6 => self.reverb.set_decay(value),
            7 => self.reverb.set_damping(value),
            _ => {}
        }
    }

    #[inline]
    pub fn latency_samples(&self) -> usize {
        if (self.bypass_mask & FX_BYPASS_COMP_LIMITER) != 0 {
            0
        } else {
            self.dynamics.latency_samples()
        }
    }

    #[inline]
    pub fn tail_samples(&self) -> usize {
        let chorus_tail = if (self.bypass_mask & FX_BYPASS_CHORUS) != 0 {
            0
        } else {
            (self.sample_rate * 0.03) as usize
        };
        let dyn_tail = if (self.bypass_mask & FX_BYPASS_COMP_LIMITER) != 0 {
            0
        } else {
            self.dynamics.latency_samples()
        };
        let rev_tail = if (self.bypass_mask & FX_BYPASS_FDN_REVERB) != 0 {
            0
        } else {
            self.reverb.tail_samples()
        };
        dyn_tail + chorus_tail + rev_tail
    }

    #[inline]
    pub fn chorus_mut(&mut self) -> &mut StereoChorus {
        &mut self.chorus
    }

    #[inline]
    pub fn phaser_mut(&mut self) -> &mut StereoPhaser {
        &mut self.phaser
    }

    #[inline]
    pub fn dynamics_mut(&mut self) -> &mut LookaheadCompressorLimiter {
        &mut self.dynamics
    }

    #[inline]
    pub fn reverb_mut(&mut self) -> &mut FdnReverb8 {
        &mut self.reverb
    }

    #[inline]
    pub fn process_sample_stereo(&mut self, in_l: f32, in_r: f32) -> (f32, f32) {
        let (c_l, c_r) = if (self.bypass_mask & FX_BYPASS_CHORUS) == 0 {
            self.chorus.process_sample_stereo(in_l, in_r)
        } else {
            (in_l, in_r)
        };
        let (p_l, p_r) = if (self.bypass_mask & FX_BYPASS_PHASER) == 0 {
            self.phaser.process_sample_stereo(c_l, c_r)
        } else {
            (c_l, c_r)
        };
        let (d_l, d_r) = if (self.bypass_mask & FX_BYPASS_COMP_LIMITER) == 0 {
            self.dynamics.process_sample_stereo(p_l, p_r)
        } else {
            (p_l, p_r)
        };
        if (self.bypass_mask & FX_BYPASS_FDN_REVERB) == 0 {
            self.reverb.process_sample_stereo(d_l, d_r)
        } else {
            (d_l, d_r)
        }
    }

    pub fn process(&mut self, in_l: &[f32], in_r: &[f32], out_l: &mut [f32], out_r: &mut [f32]) {
        let frames = in_l.len().min(in_r.len()).min(out_l.len()).min(out_r.len());
        for i in 0..frames {
            let (l, r) = self.process_sample_stereo(in_l[i], in_r[i]);
            out_l[i] = l;
            out_r[i] = r;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::f32::consts::TAU;

    #[test]
    fn dsp_effect_processor_chain_latency_limiter_and_reverb_tail() {
        let mut fx = DspEffectProcessor::new();
        fx.prepare(48_000.0, 256);
        fx.set_param(0, 0.25); // chorus_mix
        fx.set_param(1, 0.20); // phaser_mix
        fx.set_param(2, -12.0); // comp_thresh_db
        fx.set_param(3, 4.0); // comp_ratio
        fx.set_param(4, -1.0); // limiter_ceiling_db
        fx.set_param(5, 0.35); // reverb_mix
        fx.set_param(6, 0.85); // reverb_decay
        fx.set_param(7, 0.30); // reverb_damping

        assert!(fx.latency_samples() > 0);
        assert!(fx.tail_samples() > fx.latency_samples());

        let mut in_l = vec![0.0_f32; 2048];
        let mut in_r = vec![0.0_f32; 2048];
        for i in 0..2048 {
            in_l[i] = (TAU * 261.63 * i as f32 / 48_000.0).sin() * 2.0;
            in_r[i] = (TAU * 329.63 * i as f32 / 48_000.0).sin() * 2.0;
        }
        let mut out_l = vec![0.0_f32; 2048];
        let mut out_r = vec![0.0_f32; 2048];
        fx.process(&in_l, &in_r, &mut out_l, &mut out_r);
        assert!(out_l.iter().chain(out_r.iter()).all(|x| x.is_finite() && x.abs() < 1.5));

        // Dry input stops -> reverb tail sustains energy cleanly
        let silence = vec![0.0_f32; 2048];
        fx.process(&silence, &silence, &mut out_l, &mut out_r);
        let tail_energy: f64 = out_l
            .iter()
            .zip(out_r.iter())
            .map(|(&l, &r)| (l as f64) * (l as f64) + (r as f64) * (r as f64))
            .sum();
        assert!(tail_energy > 1e-2, "expected sustained FDN reverb tail, energy={tail_energy}");
    }

    #[test]
    fn e7_dynamic_bypass_mask_toggles_pdc_latency_and_reverb_tail() {
        let mut fx = DspEffectProcessor::new();
        fx.prepare(48_000.0, 256);
        assert_eq!(fx.get_bypass_mask(), 0);
        assert_eq!(fx.latency_samples(), 72);
        let full_tail = fx.tail_samples();

        // Bypass chorus + phaser + reverb, leaving ONLY lookahead limiter active -> peak at frame 72
        fx.set_bypass_mask(FX_BYPASS_CHORUS | FX_BYPASS_PHASER | FX_BYPASS_FDN_REVERB);
        assert_eq!(fx.latency_samples(), 72);
        assert!(fx.tail_samples() < full_tail);

        let mut imp = vec![0.0_f32; 128];
        imp[0] = 0.5;
        let mut out_l = vec![0.0_f32; 128];
        let mut out_r = vec![0.0_f32; 128];
        fx.process(&imp, &imp, &mut out_l, &mut out_r);
        let peak_idx_72 = out_l
            .iter()
            .enumerate()
            .max_by(|a, b| a.1.abs().total_cmp(&b.1.abs()))
            .unwrap()
            .0;
        assert_eq!(peak_idx_72, 72);

        // Now also bypass comp/limiter (bit 2) -> latency drops to 0, impulse peak lands at frame 0
        fx.set_bypass_mask(
            FX_BYPASS_CHORUS | FX_BYPASS_PHASER | FX_BYPASS_COMP_LIMITER | FX_BYPASS_FDN_REVERB,
        );
        assert_eq!(fx.latency_samples(), 0);
        assert_eq!(fx.tail_samples(), 0);
        fx.process(&imp, &imp, &mut out_l, &mut out_r);
        assert_eq!(out_l[0], 0.5);
        assert!(out_l[1..].iter().all(|&x| x == 0.0));
    }
}
