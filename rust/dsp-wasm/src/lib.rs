use dsp_core::{PolySynth, Waveform};
use wasm_bindgen::prelude::*;

/// Exposes the WASM linear memory so JS/TS can construct zero-copy Float32Array views.
#[wasm_bindgen]
pub fn wasm_memory() -> JsValue {
    wasm_bindgen::memory()
}

/// Zero-GC WASM synth handle for TypeScript / WebAudio AudioWorklet.
/// Pre-allocates stereo scratch buffers in WASM linear memory so JS can read
/// via Float32Array views without allocating inside AudioWorklet.process().
#[wasm_bindgen]
pub struct WasmPolySynth {
    synth: PolySynth,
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
        Self {
            synth,
            out_l: vec![0.0; cap],
            out_r: vec![0.0; cap],
        }
    }

    pub fn reset(&mut self) {
        self.synth.reset();
    }

    pub fn note_on(&mut self, midi_note: i32, velocity: f32) {
        self.synth.note_on(midi_note, velocity);
    }

    pub fn note_off(&mut self, midi_note: i32) {
        self.synth.note_off(midi_note);
    }

    pub fn set_waveform(&mut self, wf: u8) {
        let mut p = self.synth.params();
        p.waveform = Waveform::from(wf);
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

    pub fn set_drive(&mut self, drive: f32) {
        let mut p = self.synth.params();
        p.drive = drive;
        self.synth.set_params(p);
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
        n
    }
}
