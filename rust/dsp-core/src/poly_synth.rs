use crate::adsr::AdsrEnvelope;
use crate::delay::FractionalDelayLine;
use crate::ladder_filter::LadderFilter;
use crate::lfo::SineLfo;
use crate::oscillator::Waveform;
use crate::saturator::OversampledSaturator;
use crate::smoother::OnePoleSmoother;
use crate::svf::{SvfMode, TptSvf};
use crate::unison_osc::UnisonOscillator;

pub const MAX_VOICES: usize = 8;
pub const PROCESS_CHUNK_SIZE: usize = 64;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum FilterType {
    SvfLowpass = 0,
    Ladder24dB = 1,
}

impl From<u8> for FilterType {
    fn from(v: u8) -> Self {
        match v {
            1 => Self::Ladder24dB,
            _ => Self::SvfLowpass,
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct SynthParams {
    pub waveform: Waveform,
    pub filter_type: FilterType,
    pub cutoff_hz: f32,
    pub resonance_q: f32,
    pub filter_env_amount: f32,
    pub lfo_rate_hz: f32,
    pub lfo_depth: f32,
    pub drive: f32,
    pub attack_sec: f32,
    pub decay_sec: f32,
    pub sustain_level: f32,
    pub release_sec: f32,
    pub delay_time_sec: f32,
    pub delay_feedback: f32,
    pub delay_mix: f32,
    pub master_gain: f32,
    pub unison_voices: u8,
    pub unison_detune_cents: f32,
}

impl Default for SynthParams {
    fn default() -> Self {
        Self {
            waveform: Waveform::Saw,
            filter_type: FilterType::SvfLowpass,
            cutoff_hz: 1800.0,
            resonance_q: 1.5,
            filter_env_amount: 0.45,
            lfo_rate_hz: 1.8,
            lfo_depth: 0.15,
            drive: 1.5,
            attack_sec: 0.01,
            decay_sec: 0.18,
            sustain_level: 0.65,
            release_sec: 0.30,
            delay_time_sec: 0.28,
            delay_feedback: 0.35,
            delay_mix: 0.25,
            master_gain: 0.35,
            unison_voices: 1,
            unison_detune_cents: 12.0,
        }
    }
}

#[derive(Clone, Debug, Default)]
struct Voice {
    osc: UnisonOscillator,
    filter_l: TptSvf,
    filter_r: TptSvf,
    ladder_l: LadderFilter,
    ladder_r: LadderFilter,
    env: AdsrEnvelope,
    midi_note: i32,
    base_freq: f64,
    velocity: f32,
    pitch_bend_semis: f32,
    timbre: f32,
    pressure: f32,
    age: u64,
    active: bool,
}

pub struct PolySynth {
    sample_rate: f64,
    params: SynthParams,
    voices: [Voice; MAX_VOICES],
    note_counter: u64,
    lfo: SineLfo,
    saturator_l: OversampledSaturator,
    saturator_r: OversampledSaturator,
    delay_l: FractionalDelayLine,
    delay_r: FractionalDelayLine,
    cutoff_smoother: OnePoleSmoother,
    q_smoother: OnePoleSmoother,
    env_amt_smoother: OnePoleSmoother,
    lfo_depth_smoother: OnePoleSmoother,
    drive_smoother: OnePoleSmoother,
    gain_smoother: OnePoleSmoother,
    delay_time_smoother: OnePoleSmoother,
    delay_mix_smoother: OnePoleSmoother,
}

impl Default for PolySynth {
    fn default() -> Self {
        Self::new()
    }
}

impl PolySynth {
    pub fn new() -> Self {
        Self {
            sample_rate: 48_000.0,
            params: SynthParams::default(),
            voices: std::array::from_fn(|_| Voice::default()),
            note_counter: 0,
            lfo: SineLfo::default(),
            saturator_l: OversampledSaturator::default(),
            saturator_r: OversampledSaturator::default(),
            delay_l: FractionalDelayLine::default(),
            delay_r: FractionalDelayLine::default(),
            cutoff_smoother: OnePoleSmoother::default(),
            q_smoother: OnePoleSmoother::default(),
            env_amt_smoother: OnePoleSmoother::default(),
            lfo_depth_smoother: OnePoleSmoother::default(),
            drive_smoother: OnePoleSmoother::default(),
            gain_smoother: OnePoleSmoother::default(),
            delay_time_smoother: OnePoleSmoother::default(),
            delay_mix_smoother: OnePoleSmoother::default(),
        }
    }

    pub fn prepare(&mut self, sample_rate: f64, _max_block_size: usize) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        for v in &mut self.voices {
            v.osc.prepare(self.sample_rate);
            v.filter_l.prepare(self.sample_rate);
            v.filter_l.set_mode(SvfMode::Lowpass);
            v.filter_r.prepare(self.sample_rate);
            v.filter_r.set_mode(SvfMode::Lowpass);
            v.ladder_l.prepare(self.sample_rate);
            v.ladder_r.prepare(self.sample_rate);
            v.env.prepare(self.sample_rate);
            v.active = false;
            v.midi_note = -1;
            v.base_freq = 0.0;
            v.pitch_bend_semis = 0.0;
            v.timbre = 0.0;
            v.pressure = 0.0;
            v.age = 0;
        }
        self.lfo.prepare(self.sample_rate);
        self.saturator_l.prepare(self.sample_rate);
        self.saturator_r.prepare(self.sample_rate);
        self.delay_l.prepare(self.sample_rate, 2.0);
        self.delay_r.prepare(self.sample_rate, 2.0);

        self.cutoff_smoother.prepare(self.sample_rate, 12.0);
        self.q_smoother.prepare(self.sample_rate, 12.0);
        self.env_amt_smoother.prepare(self.sample_rate, 12.0);
        self.lfo_depth_smoother.prepare(self.sample_rate, 12.0);
        self.drive_smoother.prepare(self.sample_rate, 12.0);
        self.gain_smoother.prepare(self.sample_rate, 10.0);
        self.delay_time_smoother.prepare(self.sample_rate, 25.0);
        self.delay_mix_smoother.prepare(self.sample_rate, 10.0);
        self.reset();
    }

    pub fn reset(&mut self) {
        for v in &mut self.voices {
            v.osc.reset(0.0);
            v.filter_l.reset();
            v.filter_r.reset();
            v.ladder_l.reset();
            v.ladder_r.reset();
            v.env.reset();
            v.active = false;
            v.midi_note = -1;
            v.base_freq = 0.0;
            v.pitch_bend_semis = 0.0;
            v.timbre = 0.0;
            v.pressure = 0.0;
            v.age = 0;
        }
        self.lfo.reset();
        self.saturator_l.reset();
        self.saturator_r.reset();
        self.delay_l.reset();
        self.delay_r.reset();
        self.cutoff_smoother.reset(self.params.cutoff_hz);
        self.q_smoother.reset(self.params.resonance_q);
        self.env_amt_smoother.reset(self.params.filter_env_amount);
        self.lfo_depth_smoother.reset(self.params.lfo_depth);
        self.drive_smoother.reset(self.params.drive);
        self.gain_smoother.reset(self.params.master_gain);
        self.delay_time_smoother.reset(self.params.delay_time_sec);
        self.delay_mix_smoother.reset(self.params.delay_mix);
        self.note_counter = 0;
    }

    pub fn params(&self) -> SynthParams {
        self.params
    }

    pub fn set_params(&mut self, mut p: SynthParams) {
        p.unison_voices = p.unison_voices.clamp(1, 7);
        p.unison_detune_cents = p.unison_detune_cents.clamp(0.0, 50.0);
        self.params = p;
        self.cutoff_smoother
            .set_target(p.cutoff_hz.clamp(20.0, (self.sample_rate * 0.45) as f32));
        self.q_smoother.set_target(p.resonance_q.clamp(0.5, 12.0));
        self.env_amt_smoother
            .set_target(p.filter_env_amount.clamp(-1.0, 1.0));
        self.lfo.set_rate_hz(p.lfo_rate_hz);
        self.lfo_depth_smoother
            .set_target(p.lfo_depth.clamp(0.0, 1.0));
        self.drive_smoother.set_target(p.drive.clamp(1.0, 8.0));
        self.gain_smoother.set_target(p.master_gain.clamp(0.0, 1.5));
        self.delay_time_smoother
            .set_target(p.delay_time_sec.clamp(0.01, 1.5));
        self.delay_mix_smoother
            .set_target(p.delay_mix.clamp(0.0, 1.0));
        for v in &mut self.voices {
            v.osc.set_waveform(p.waveform);
            v.osc.set_unison(p.unison_voices, p.unison_detune_cents);
            v.env
                .set_params(p.attack_sec, p.decay_sec, p.sustain_level, p.release_sec);
        }
    }

    pub fn note_on(&mut self, midi_note: i32, velocity: f32) {
        if velocity <= 0.0 {
            self.note_off(midi_note);
            return;
        }
        // Release-stage-first voice stealing:
        // 1) idle voice
        // 2) releasing voice with lowest envelope level (oldest tie-breaker)
        // 3) oldest active voice
        let chosen_idx = self
            .voices
            .iter()
            .position(|v| !v.env.is_active())
            .or_else(|| {
                self.voices
                    .iter()
                    .enumerate()
                    .filter(|(_, v)| v.env.is_releasing())
                    .min_by(|(_, a), (_, b)| {
                        a.env
                            .level()
                            .total_cmp(&b.env.level())
                            .then_with(|| a.age.cmp(&b.age))
                    })
                    .map(|(i, _)| i)
            })
            .unwrap_or_else(|| {
                self.voices
                    .iter()
                    .enumerate()
                    .min_by_key(|(_, v)| v.age)
                    .map(|(i, _)| i)
                    .unwrap_or(0)
            });

        self.note_counter += 1;
        let freq = 440.0 * 2.0_f64.powf((midi_note as f64 - 69.0) / 12.0);
        let v = &mut self.voices[chosen_idx];
        v.midi_note = midi_note;
        v.base_freq = freq;
        v.velocity = velocity.clamp(0.0, 1.0);
        v.pitch_bend_semis = 0.0;
        v.timbre = 0.0;
        v.pressure = 0.0;
        v.age = self.note_counter;
        v.active = true;
        v.osc.set_waveform(self.params.waveform);
        v.osc.set_unison(self.params.unison_voices, self.params.unison_detune_cents);
        v.osc.set_frequency(freq);
        v.osc.reset(0.0);
        v.filter_l.reset();
        v.filter_r.reset();
        v.ladder_l.reset();
        v.ladder_r.reset();
        v.env.set_params(
            self.params.attack_sec,
            self.params.decay_sec,
            self.params.sustain_level,
            self.params.release_sec,
        );
        v.env.note_on();
    }

    pub fn note_off(&mut self, midi_note: i32) {
        for v in &mut self.voices {
            if v.active && v.midi_note == midi_note {
                v.env.note_off();
                v.active = false;
            }
        }
    }

    /// Per-note MPE expression: pitch bend in semitones, timbre (`-1..1` -> ±2 octaves
    /// cutoff offset), and pressure (`0..1` -> resonance/gain boost).
    pub fn set_note_expression(
        &mut self,
        midi_note: i32,
        pitch_bend_semis: f32,
        timbre: f32,
        pressure: f32,
    ) {
        let bend = pitch_bend_semis.clamp(-48.0, 48.0);
        let tim = timbre.clamp(-1.0, 1.0);
        let pres = pressure.clamp(0.0, 1.0);
        for v in &mut self.voices {
            if v.env.is_active() && v.midi_note == midi_note {
                v.pitch_bend_semis = bend;
                v.timbre = tim;
                v.pressure = pres;
                let bent_freq = v.base_freq * 2.0_f64.powf(bend as f64 / 12.0);
                v.osc.set_frequency(bent_freq);
            }
        }
    }

    /// Splits arbitrary host buffers into fixed 64-sample planar chunks (`fundsp` / `nih-plug`
    /// pattern) for cache-friendly, bounded-stack real-time rendering.
    pub fn process_chunked(&mut self, out_l: &mut [f32], out_r: &mut [f32]) {
        let frames = out_l.len().min(out_r.len());
        let mut offset = 0;
        while offset < frames {
            let end = (offset + PROCESS_CHUNK_SIZE).min(frames);
            self.process(&mut out_l[offset..end], &mut out_r[offset..end]);
            offset = end;
        }
    }

    pub fn process(&mut self, out_l: &mut [f32], out_r: &mut [f32]) {
        let frames = out_l.len().min(out_r.len());
        let fb = self.params.delay_feedback.clamp(0.0, 0.92);
        let max_cutoff = (self.sample_rate * 0.45) as f32;
        let stereo_unison = self.params.unison_voices > 1;

        for (l_slot, r_slot) in out_l[..frames].iter_mut().zip(out_r[..frames].iter_mut()) {
            let base_cutoff = self.cutoff_smoother.next();
            let q = self.q_smoother.next();
            let env_amt = self.env_amt_smoother.next();
            let lfo_mod = self.lfo.next() * self.lfo_depth_smoother.next() * 2.0;
            let drive = self.drive_smoother.next();
            let gain = self.gain_smoother.next();
            let delay_sec = self.delay_time_smoother.next();
            let mix = self.delay_mix_smoother.next();

            let (dry_l, dry_r) = if !stereo_unison {
                let mut sum = 0.0_f32;
                for v in &mut self.voices {
                    if !v.env.is_active() {
                        continue;
                    }
                    let env_val = v.env.next();
                    let (osc_l, _) = v.osc.next_stereo();
                    let pressure_gain = 1.0 + v.pressure * 0.5;
                    let raw = osc_l * v.velocity * env_val * pressure_gain;
                    let octaves = env_val * env_amt * 4.0 + lfo_mod + v.timbre * 2.0;
                    let mod_cutoff = (base_cutoff * octaves.exp2()).clamp(20.0, max_cutoff);
                    let voice_q = (q + v.pressure * 3.0).clamp(0.5, 12.0);
                    match self.params.filter_type {
                        FilterType::SvfLowpass => {
                            v.filter_l.set_params(mod_cutoff, voice_q);
                            sum += v.filter_l.process_sample(raw);
                        }
                        FilterType::Ladder24dB => {
                            let norm_res = ((voice_q - 0.5) / 11.5).clamp(0.0, 1.0);
                            v.ladder_l.set_params(mod_cutoff, norm_res);
                            sum += v.ladder_l.process_sample(raw);
                        }
                    }
                }
                let dry = self.saturator_l.process_sample(sum * 0.45, drive) * gain;
                (dry, dry)
            } else {
                let mut sum_l = 0.0_f32;
                let mut sum_r = 0.0_f32;
                for v in &mut self.voices {
                    if !v.env.is_active() {
                        continue;
                    }
                    let env_val = v.env.next();
                    let (osc_l, osc_r) = v.osc.next_stereo();
                    let pressure_gain = 1.0 + v.pressure * 0.5;
                    let scale = v.velocity * env_val * pressure_gain;
                    let raw_l = osc_l * scale;
                    let raw_r = osc_r * scale;
                    let octaves = env_val * env_amt * 4.0 + lfo_mod + v.timbre * 2.0;
                    let mod_cutoff = (base_cutoff * octaves.exp2()).clamp(20.0, max_cutoff);
                    let voice_q = (q + v.pressure * 3.0).clamp(0.5, 12.0);
                    match self.params.filter_type {
                        FilterType::SvfLowpass => {
                            v.filter_l.set_params(mod_cutoff, voice_q);
                            v.filter_r.set_params(mod_cutoff, voice_q);
                            sum_l += v.filter_l.process_sample(raw_l);
                            sum_r += v.filter_r.process_sample(raw_r);
                        }
                        FilterType::Ladder24dB => {
                            let norm_res = ((voice_q - 0.5) / 11.5).clamp(0.0, 1.0);
                            v.ladder_l.set_params(mod_cutoff, norm_res);
                            v.ladder_r.set_params(mod_cutoff, norm_res);
                            sum_l += v.ladder_l.process_sample(raw_l);
                            sum_r += v.ladder_r.process_sample(raw_r);
                        }
                    }
                }
                let dl = self.saturator_l.process_sample(sum_l * 0.45, drive) * gain;
                let dr = self.saturator_r.process_sample(sum_r * 0.45, drive) * gain;
                (dl, dr)
            };

            let delayed_l = self.delay_l.read_seconds(delay_sec);
            let delayed_r = self.delay_r.read_seconds(delay_sec * 1.125);

            self.delay_l.push(dry_l + delayed_r * fb);
            self.delay_r.push(dry_r + delayed_l * fb);

            *l_slot = dry_l * (1.0 - mix) + delayed_l * mix;
            *r_slot = dry_r * (1.0 - mix) + delayed_r * mix;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::offline_ops::zero_phase_filtfilt;
    use crate::oscillator::PolyBlepOscillator;

    #[test]
    fn svf_unit_impulse_dc_gain() {
        let mut lp = TptSvf::default();
        lp.prepare(48_000.0);
        lp.set_mode(SvfMode::Lowpass);
        lp.set_params(1000.0, 0.7071);

        let mut dc_sum = 0.0_f64;
        for i in 0..4096 {
            let y = lp.process_sample(if i == 0 { 1.0 } else { 0.0 });
            assert!(y.is_finite());
            dc_sum += y as f64;
        }
        assert!((dc_sum - 1.0).abs() < 1e-3, "dc_sum={dc_sum}");
    }

    #[test]
    fn block_size_invariance() {
        let render = |chunks: &[usize]| -> (Vec<f32>, Vec<f32>) {
            let mut s = PolySynth::new();
            s.prepare(48_000.0, 1024);
            s.note_on(60, 0.8);
            s.note_on(64, 0.7);
            s.note_on(67, 0.75);
            let total = 4096;
            let mut l = vec![0.0_f32; total];
            let mut r = vec![0.0_f32; total];
            let mut pos = 0;
            let mut idx = 0;
            while pos < total {
                let n = chunks[idx % chunks.len()].min(total - pos);
                s.process(&mut l[pos..pos + n], &mut r[pos..pos + n]);
                pos += n;
                idx += 1;
            }
            (l, r)
        };

        let (ref_l, ref_r) = render(&[1]);
        let (prime_l, prime_r) = render(&[13, 257, 7, 193]);
        for i in 0..ref_l.len() {
            assert!((ref_l[i] - prime_l[i]).abs() < 1e-6);
            assert!((ref_r[i] - prime_r[i]).abs() < 1e-6);
        }
    }

    #[test]
    fn polyblep_bounds_all_waveforms() {
        let mut osc = PolyBlepOscillator::default();
        osc.prepare(48_000.0);
        for wf in [Waveform::Sine, Waveform::Saw, Waveform::Square] {
            osc.set_waveform(wf);
            for freq in [20.0, 440.0, 4000.0, 16000.0] {
                osc.set_frequency(freq);
                osc.reset(0.0);
                for _ in 0..1024 {
                    let y = osc.next();
                    assert!(y.is_finite() && y.abs() <= 1.15, "wf={wf:?} freq={freq} y={y}");
                }
            }
        }
    }

    #[test]
    fn zero_phase_filtfilt_symmetry() {
        let n = 512;
        let mid = n / 2;
        let mut ir = vec![0.0_f32; n];
        ir[mid] = 1.0;
        zero_phase_filtfilt(&mut ir, 48_000.0, 1500.0, 1.0, SvfMode::Lowpass);
        for k in 1..100 {
            assert!((ir[mid - k] - ir[mid + k]).abs() < 1e-5);
        }
    }

    #[test]
    fn release_stage_first_voice_stealing() {
        let mut synth = PolySynth::new();
        synth.prepare(48_000.0, 256);
        let mut p = synth.params();
        p.attack_sec = 0.005;
        p.release_sec = 0.5;
        synth.set_params(p);

        // Fill all 8 voices (notes 60..68)
        for n in 60..68 {
            synth.note_on(n, 0.8);
        }
        let mut l = [0.0_f32; 512];
        let mut r = [0.0_f32; 512];
        synth.process(&mut l, &mut r);

        // Release note 65 first (newer than 60..64), let it decay further
        synth.note_off(65);
        synth.process(&mut l, &mut r);
        synth.process(&mut l, &mut r);

        // Release note 66 later (higher remaining level than 65)
        synth.note_off(66);
        synth.process(&mut l, &mut r);

        // Next note should steal voice 5 (note 65, lowest releasing level), NOT voice 0 (note 60, oldest active)
        synth.note_on(72, 0.9);
        assert_eq!(synth.voices[5].midi_note, 72);
        assert_eq!(synth.voices[0].midi_note, 60);

        // Next note should steal voice 6 (note 66, remaining releasing voice)
        synth.note_on(74, 0.9);
        assert_eq!(synth.voices[6].midi_note, 74);
        assert_eq!(synth.voices[0].midi_note, 60);

        // Now all 8 voices are active (none releasing); next note steals oldest active (voice 0, note 60)
        synth.note_on(76, 0.9);
        assert_eq!(synth.voices[0].midi_note, 76);
    }

    #[test]
    fn ladder_filter_mode_renders_finite_audio() {
        let mut synth = PolySynth::new();
        synth.prepare(48_000.0, 256);
        let mut p = synth.params();
        p.filter_type = FilterType::Ladder24dB;
        p.cutoff_hz = 900.0;
        p.resonance_q = 6.0;
        synth.set_params(p);
        synth.note_on(48, 0.85);
        synth.note_on(55, 0.8);

        let mut l = vec![0.0_f32; 2048];
        let mut r = vec![0.0_f32; 2048];
        synth.process(&mut l, &mut r);

        let peak = l
            .iter()
            .chain(r.iter())
            .fold(0.0_f32, |acc, &x| {
                assert!(x.is_finite());
                acc.max(x.abs())
            });
        assert!(peak > 0.01, "expected audible output in Ladder24dB mode, peak={peak}");
    }

    #[test]
    fn process_chunked_matches_process_exactly() {
        let mut s1 = PolySynth::new();
        let mut s2 = PolySynth::new();
        s1.prepare(48_000.0, 512);
        s2.prepare(48_000.0, 512);
        let mut p = s1.params();
        p.unison_voices = 5;
        p.unison_detune_cents = 15.0;
        p.delay_mix = 0.0;
        s1.set_params(p);
        s2.set_params(p);
        s1.note_on(60, 0.85);
        s2.note_on(60, 0.85);

        let n = 1000; // non-multiple of 64
        let mut l1 = vec![0.0_f32; n];
        let mut r1 = vec![0.0_f32; n];
        let mut l2 = vec![0.0_f32; n];
        let mut r2 = vec![0.0_f32; n];

        s1.process(&mut l1, &mut r1);
        s2.process_chunked(&mut l2, &mut r2);

        let mut stereo_diff = 0.0_f64;
        for i in 0..n {
            assert_eq!(l1[i].to_bits(), l2[i].to_bits());
            assert_eq!(r1[i].to_bits(), r2[i].to_bits());
            let d = (l1[i] - r1[i]) as f64;
            stereo_diff += d * d;
        }
        assert!(
            stereo_diff > 0.01,
            "expected true stereo width with 5-voice unison and delay_mix=0, stereo_diff={stereo_diff}"
        );
    }

    #[test]
    fn mpe_note_expression_modulates_targeted_voice_cleanly() {
        let mut base = PolySynth::new();
        let mut expr = PolySynth::new();
        base.prepare(48_000.0, 512);
        expr.prepare(48_000.0, 512);

        base.note_on(60, 0.8);
        expr.note_on(60, 0.8);
        // Zero expression must preserve bit-exact baseline output
        expr.set_note_expression(60, 0.0, 0.0, 0.0);

        let mut bl = vec![0.0_f32; 512];
        let mut br = vec![0.0_f32; 512];
        let mut el = vec![0.0_f32; 512];
        let mut er = vec![0.0_f32; 512];
        base.process(&mut bl, &mut br);
        expr.process(&mut el, &mut er);
        for i in 0..512 {
            assert_eq!(bl[i].to_bits(), el[i].to_bits());
            assert_eq!(br[i].to_bits(), er[i].to_bits());
        }

        // Non-zero MPE expression (+2 semitones pitch bend, +0.5 timbre, +0.4 pressure)
        expr.set_note_expression(60, 2.0, 0.5, 0.4);
        base.process(&mut bl, &mut br);
        expr.process(&mut el, &mut er);

        let mut diff_energy = 0.0_f64;
        for i in 0..512 {
            assert!(el[i].is_finite() && er[i].is_finite());
            let d = (el[i] - bl[i]) as f64;
            diff_energy += d * d;
        }
        assert!(
            diff_energy > 0.01,
            "expected MPE expression to alter output cleanly, diff_energy={diff_energy}"
        );
    }
}
