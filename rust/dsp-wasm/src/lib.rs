use dsp_core::{
    FdnReverb8, FilterType, PolySynth, SpectralMode, StereoChorus, StftProcessor, Waveform,
};
use wasm_bindgen::prelude::*;

/// Exposes the WASM linear memory so JS/TS can construct zero-copy Float32Array views.
#[wasm_bindgen]
pub fn wasm_memory() -> JsValue {
    wasm_bindgen::memory()
}

/// Zero-GC WASM synth + stereo STFT spectral FX + StereoChorus + 8x8 FDN Reverb handle
/// for TypeScript / WebAudio AudioWorklet.
#[wasm_bindgen]
pub struct WasmPolySynth {
    synth: PolySynth,
    stft_l: StftProcessor,
    stft_r: StftProcessor,
    spectral_enabled: bool,
    chorus: StereoChorus,
    reverb: FdnReverb8,
    out_l: Vec<f32>,
    out_r: Vec<f32>,
}

#[wasm_bindgen]
impl WasmPolySynth {
    #[wasm_bindgen(constructor)]
    pub fn new(sample_rate: f64, max_block_size: usize) -> Self {
        let cap = max_block_size.max(128);
        let mut synth = PolySynth::new();
        synth.prepare(sample_rate, cap);

        let mut chorus = StereoChorus::new();
        chorus.prepare(sample_rate);
        chorus.set_mix(0.0);

        let mut reverb = FdnReverb8::new();
        reverb.prepare(sample_rate);
        reverb.set_mix(0.0);
        reverb.set_decay(0.82);

        Self {
            synth,
            stft_l: StftProcessor::new(),
            stft_r: StftProcessor::new(),
            spectral_enabled: false,
            chorus,
            reverb,
            out_l: vec![0.0; cap],
            out_r: vec![0.0; cap],
        }
    }

    pub fn reset(&mut self) {
        self.synth.reset();
        self.stft_l.reset();
        self.stft_r.reset();
        self.chorus.reset();
        self.reverb.reset();
    }

    pub fn panic(&mut self) {
        self.synth.panic();
        self.stft_l.reset();
        self.stft_r.reset();
        self.chorus.reset();
        self.reverb.reset();
    }

    pub fn set_sustain(&mut self, down: bool) {
        self.synth.set_sustain_pedal(down);
    }

    pub fn note_on(&mut self, midi_note: i32, velocity: f32) {
        self.synth.note_on(midi_note, velocity);
    }

    pub fn note_off(&mut self, midi_note: i32) {
        self.synth.note_off(midi_note);
    }

    pub fn set_note_expression(
        &mut self,
        midi_note: i32,
        pitch_bend_semis: f32,
        timbre: f32,
        pressure: f32,
    ) {
        self.synth
            .set_note_expression(midi_note, pitch_bend_semis, timbre, pressure);
    }

    pub fn set_waveform(&mut self, wf: u8) {
        let mut p = self.synth.params();
        p.waveform = Waveform::from(wf);
        self.synth.set_params(p);
    }

    pub fn set_filter_type(&mut self, filter_type: u8) {
        let mut p = self.synth.params();
        p.filter_type = FilterType::from(filter_type);
        self.synth.set_params(p);
    }

    pub fn set_unison(&mut self, voices: u8, detune_cents: f32) {
        let mut p = self.synth.params();
        p.unison_voices = voices.clamp(1, 7);
        p.unison_detune_cents = detune_cents.clamp(0.0, 50.0);
        self.synth.set_params(p);
    }

    pub fn set_cutoff(&mut self, hz: f32) {
        let mut p = self.synth.params();
        p.cutoff_hz = hz;
        self.synth.set_params(p);
    }

    pub fn set_resonance(&mut self, q: f32) {
        let mut p = self.synth.params();
        p.resonance_q = q;
        self.synth.set_params(p);
    }

    pub fn set_filter_env_amount(&mut self, amt: f32) {
        let mut p = self.synth.params();
        p.filter_env_amount = amt;
        self.synth.set_params(p);
    }

    pub fn set_lfo_rate(&mut self, hz: f32) {
        let mut p = self.synth.params();
        p.lfo_rate_hz = hz;
        self.synth.set_params(p);
    }

    pub fn set_lfo_depth(&mut self, depth: f32) {
        let mut p = self.synth.params();
        p.lfo_depth = depth;
        self.synth.set_params(p);
    }

    pub fn set_drive(&mut self, drive: f32) {
        let mut p = self.synth.params();
        p.drive = drive;
        self.synth.set_params(p);
    }

    pub fn set_delay_mix(&mut self, mix: f32) {
        let mut p = self.synth.params();
        p.delay_mix = mix;
        self.synth.set_params(p);
    }

    pub fn set_chorus_mix(&mut self, mix: f32) {
        let clamped = mix.clamp(0.0, 1.0);
        if clamped == 0.0 && self.chorus.mix() > 0.0 {
            self.chorus.reset();
        }
        self.chorus.set_mix(clamped);
    }

    pub fn set_reverb_mix(&mut self, mix: f32) {
        let clamped = mix.clamp(0.0, 1.0);
        if clamped == 0.0 && self.reverb.mix() > 0.0 {
            self.reverb.reset();
        }
        self.reverb.set_mix(clamped);
    }

    pub fn set_reverb_decay(&mut self, decay: f32) {
        self.reverb.set_decay(decay);
    }

    pub fn set_master_gain(&mut self, gain: f32) {
        let mut p = self.synth.params();
        p.master_gain = gain;
        self.synth.set_params(p);
    }

    /// 0 = Off (zero latency), 1 = Spectral Gate, 2 = Spectral Freeze, 3 = Robotize
    pub fn set_spectral_mode(&mut self, mode: u8) {
        if mode == 0 {
            self.spectral_enabled = false;
            self.stft_l.reset();
            self.stft_r.reset();
        } else {
            let sm = SpectralMode::from(mode);
            self.stft_l.set_mode(sm);
            self.stft_r.set_mode(sm);
            self.spectral_enabled = true;
        }
    }

    pub fn set_spectral_threshold(&mut self, threshold: f32) {
        self.stft_l.set_threshold(threshold);
        self.stft_r.set_threshold(threshold);
    }

    pub fn set_spectral_mix(&mut self, mix: f32) {
        self.stft_l.set_mix(mix);
        self.stft_r.set_mix(mix);
    }

    pub fn out_l_ptr(&self) -> *const f32 {
        self.out_l.as_ptr()
    }

    pub fn out_r_ptr(&self) -> *const f32 {
        self.out_r.as_ptr()
    }

    pub fn max_block_size(&self) -> usize {
        self.out_l.len()
    }

    /// Renders `num_frames` (clamped to `max_block_size`) into internal linear memory buffers.
    pub fn render_block(&mut self, num_frames: usize) -> usize {
        let n = num_frames.min(self.out_l.len());
        self.synth.process(&mut self.out_l[..n], &mut self.out_r[..n]);
        if self.spectral_enabled {
            self.stft_l.process_block(&mut self.out_l[..n]);
            self.stft_r.process_block(&mut self.out_r[..n]);
        }
        if self.chorus.mix() > 0.0 {
            self.chorus
                .process_stereo_in_place(&mut self.out_l[..n], &mut self.out_r[..n]);
        }
        if self.reverb.mix() > 0.0 {
            self.reverb
                .process_stereo_in_place(&mut self.out_l[..n], &mut self.out_r[..n]);
        }
        n
    }
}
