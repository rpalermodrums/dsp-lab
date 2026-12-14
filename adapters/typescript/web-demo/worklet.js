// Minimal TextDecoder fallback for AudioWorkletGlobalScope environments
if (typeof globalThis.TextDecoder === "undefined") {
  globalThis.TextDecoder = class {
    decode(bytes) {
      let s = "";
      if (bytes) {
        for (let i = 0; i < bytes.length; i++) s += String.fromCharCode(bytes[i]);
      }
      return s;
    }
  };
}

import { initSync, WasmPolySynth, wasm_memory } from "./pkg-web/dsp_wasm.js";

class DspLabWorkletProcessor extends AudioWorkletProcessor {
  constructor(options) {
    super();
    this.synth = null;
    this.memory = null;
    this.cachedBuffer = null;
    this.viewL = null;
    this.viewR = null;
    this.maxBlock = 128;

    const opts = options?.processorOptions || {};
    if (opts.wasmBytes) {
      initSync({ module: opts.wasmBytes });
      this.memory = wasm_memory();
      this.synth = new WasmPolySynth(opts.sampleRate || sampleRate || 48000, this.maxBlock);
      this.refreshViews();
    }

    this.port.onmessage = (ev) => {
      if (!this.synth) return;
      const m = ev.data;
      switch (m.type) {
        case "noteOn": this.synth.note_on(m.note, m.velocity ?? 0.8); break;
        case "noteOff": this.synth.note_off(m.note); break;
        case "reset": this.synth.reset(); break;
        case "waveform": this.synth.set_waveform(m.value); break;
        case "cutoff": this.synth.set_cutoff(m.value); break;
        case "resonance": this.synth.set_resonance(m.value); break;
        case "filterEnvAmt": this.synth.set_filter_env_amount(m.value); break;
        case "lfoRate": this.synth.set_lfo_rate(m.value); break;
        case "lfoDepth": this.synth.set_lfo_depth(m.value); break;
        case "drive": this.synth.set_drive(m.value); break;
        case "delayMix": this.synth.set_delay_mix(m.value); break;
        case "gain": this.synth.set_master_gain(m.value); break;
        case "spectralMode": this.synth.set_spectral_mode(m.value); break;
        case "spectralThreshold": this.synth.set_spectral_threshold(m.value); break;
        case "spectralMix": this.synth.set_spectral_mix(m.value); break;
      }
    };
  }

  refreshViews() {
    if (!this.memory || !this.synth) return;
    const buf = this.memory.buffer;
    if (buf !== this.cachedBuffer) {
      this.cachedBuffer = buf;
      this.viewL = new Float32Array(buf, this.synth.out_l_ptr(), this.maxBlock);
      this.viewR = new Float32Array(buf, this.synth.out_r_ptr(), this.maxBlock);
    }
  }

  process(_inputs, outputs) {
    const out = outputs[0];
    if (!this.synth || !out || out.length === 0) return true;

    const frames = out[0].length;
    const n = this.synth.render_block(frames);
    this.refreshViews();

    out[0].set(this.viewL.subarray(0, n));
    if (out.length > 1) {
      out[1].set(this.viewR.subarray(0, n));
    }
    return true;
  }
}

registerProcessor("dsplab-synth-processor", DspLabWorkletProcessor);
