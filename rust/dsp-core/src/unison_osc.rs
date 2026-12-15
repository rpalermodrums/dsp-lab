use std::f64::consts::PI;

use crate::oscillator::{PolyBlepOscillator, Waveform};

pub const MAX_UNISON_VOICES: usize = 7;

/// Multi-voice unison oscillator wrapping 1..=7 `PolyBlepOscillator`s with
/// symmetric detune in cents, deterministic golden-ratio phase spread, and
/// constant-power stereo panning.
///
/// When `unison_voices == 1`, `next_stereo()` returns `(s, s)` bit-identically
/// to a single `PolyBlepOscillator`.
#[derive(Clone, Debug)]
pub struct UnisonOscillator {
    oscs: [PolyBlepOscillator; MAX_UNISON_VOICES],
    sample_rate: f64,
    base_frequency: f64,
    waveform: Waveform,
    unison_voices: u8,
    detune_cents: f32,
    pan_l: [f32; MAX_UNISON_VOICES],
    pan_r: [f32; MAX_UNISON_VOICES],
    norm_gain: f32,
}

impl Default for UnisonOscillator {
    fn default() -> Self {
        let mut osc = Self {
            oscs: std::array::from_fn(|_| PolyBlepOscillator::default()),
            sample_rate: 48_000.0,
            base_frequency: 440.0,
            waveform: Waveform::Saw,
            unison_voices: 1,
            detune_cents: 12.0,
            pan_l: [1.0; MAX_UNISON_VOICES],
            pan_r: [1.0; MAX_UNISON_VOICES],
            norm_gain: 1.0,
        };
        osc.update_layout();
        osc
    }
}

impl UnisonOscillator {
    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 {
            sample_rate
        } else {
            48_000.0
        };
        for osc in &mut self.oscs {
            osc.prepare(self.sample_rate);
        }
        self.update_layout();
    }

    pub fn reset(&mut self, base_phase: f64) {
        self.oscs[0].reset(base_phase);
        // Deterministic golden-ratio phase spread avoids coherent cancellation
        // across both even and odd unison voice counts.
        const GOLDEN_RATIO_CONJ: f64 = 0.618_033_988_749_894_9;
        for (i, osc) in self.oscs.iter_mut().enumerate().skip(1) {
            let phase = base_phase + (i as f64) * GOLDEN_RATIO_CONJ;
            osc.reset(phase);
        }
    }

    #[inline]
    pub fn set_waveform(&mut self, wf: Waveform) {
        self.waveform = wf;
        for osc in &mut self.oscs {
            osc.set_waveform(wf);
        }
    }

    #[inline]
    pub fn set_frequency(&mut self, hz: f64) {
        self.base_frequency = hz;
        self.update_frequencies();
    }

    #[inline]
    pub fn set_unison(&mut self, voices: u8, detune_cents: f32) {
        let clamped_voices = voices.clamp(1, MAX_UNISON_VOICES as u8);
        let clamped_detune = detune_cents.clamp(0.0, 50.0);
        if clamped_voices != self.unison_voices || (clamped_detune - self.detune_cents).abs() > 1e-6
        {
            self.unison_voices = clamped_voices;
            self.detune_cents = clamped_detune;
            self.update_layout();
        }
    }

    #[inline]
    pub fn unison_voices(&self) -> u8 {
        self.unison_voices
    }

    #[inline]
    pub fn detune_cents(&self) -> f32 {
        self.detune_cents
    }

    fn update_layout(&mut self) {
        let n = self.unison_voices as usize;
        if n <= 1 {
            self.pan_l[0] = 1.0;
            self.pan_r[0] = 1.0;
            self.norm_gain = 1.0;
        } else {
            self.norm_gain = 1.0 / (n as f32).sqrt();
            let denom = (n - 1) as f64;
            for i in 0..n {
                // Symmetric normalized position in [-1.0, +1.0]
                let pos = (2.0 * i as f64) / denom - 1.0;
                // Constant-power stereo pan law: angle in [0, PI/2]
                let angle = (pos + 1.0) * 0.25 * PI;
                self.pan_l[i] = angle.cos() as f32;
                self.pan_r[i] = angle.sin() as f32;
            }
        }
        self.update_frequencies();
    }

    fn update_frequencies(&mut self) {
        let n = self.unison_voices as usize;
        if n <= 1 {
            self.oscs[0].set_frequency(self.base_frequency);
            return;
        }
        let denom = (n - 1) as f64;
        let detune = self.detune_cents as f64;
        for i in 0..n {
            let pos = (2.0 * i as f64) / denom - 1.0;
            let cents = pos * detune;
            let freq = self.base_frequency * 2.0_f64.powf(cents / 1200.0);
            self.oscs[i].set_frequency(freq);
        }
    }

    #[inline]
    pub fn next_stereo(&mut self) -> (f32, f32) {
        if self.unison_voices <= 1 {
            let s = self.oscs[0].next();
            return (s, s);
        }
        let n = self.unison_voices as usize;
        let mut sum_l = 0.0_f32;
        let mut sum_r = 0.0_f32;
        for i in 0..n {
            let s = self.oscs[i].next();
            sum_l += s * self.pan_l[i];
            sum_r += s * self.pan_r[i];
        }
        (sum_l * self.norm_gain, sum_r * self.norm_gain)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn single_voice_matches_polyblep_identically() {
        let mut single = PolyBlepOscillator::default();
        single.prepare(48_000.0);
        single.set_waveform(Waveform::Saw);
        single.set_frequency(220.0);
        single.reset(0.0);

        let mut unison = UnisonOscillator::default();
        unison.prepare(48_000.0);
        unison.set_waveform(Waveform::Saw);
        unison.set_unison(1, 25.0);
        unison.set_frequency(220.0);
        unison.reset(0.0);

        for _ in 0..1024 {
            let expected = single.next();
            let (l, r) = unison.next_stereo();
            assert_eq!(l.to_bits(), expected.to_bits());
            assert_eq!(r.to_bits(), expected.to_bits());
        }
    }

    #[test]
    fn five_voice_unison_produces_stereo_width_and_finite_bounds() {
        let mut unison = UnisonOscillator::default();
        unison.prepare(48_000.0);
        unison.set_waveform(Waveform::Saw);
        unison.set_unison(5, 18.0);
        unison.set_frequency(110.0);
        unison.reset(0.0);

        let mut max_abs = 0.0_f32;
        let mut stereo_diff_energy = 0.0_f64;
        for _ in 0..2048 {
            let (l, r) = unison.next_stereo();
            assert!(l.is_finite() && r.is_finite());
            max_abs = max_abs.max(l.abs()).max(r.abs());
            let d = (l - r) as f64;
            stereo_diff_energy += d * d;
        }
        assert!(max_abs > 0.1 && max_abs < 3.0, "max_abs={max_abs}");
        assert!(
            stereo_diff_energy > 1.0,
            "expected stereo spread in 5-voice unison, diff_energy={stereo_diff_energy}"
        );
    }
}
