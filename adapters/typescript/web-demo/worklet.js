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

const SAB_RING_LEN = 1024;
const SAB_RING_MASK = SAB_RING_LEN - 1;

class DspLabWorkletProcessor extends AudioWorkletProcessor {
  static get parameterDescriptors() {
    return [
      {
        name: "cutoff",
        defaultValue: 1800,
        minValue: 40,
        maxValue: 14000,
        automationRate: "k-rate",
      },
      {
        name: "gain",
        defaultValue: 0.35,
        minValue: 0,
        maxValue: 1,
        automationRate: "k-rate",
      },
      {
        name: "drive",
        defaultValue: 1.5,
        minValue: 1,
        maxValue: 8,
        automationRate: "k-rate",
      },
    ];
  }

  constructor(options) {
    super();
    this.synth = null;
    this.memory = null;
    this.cachedBuffer = null;
    this.viewL = null;
    this.viewR = null;
    this.maxBlock = 128;

    this.lastParamCutoff = 1800;
    this.lastParamGain = 0.35;
    this.lastParamDrive = 1.5;

    this.sabRing = null;
    this.sabWriteIdx = null;
    this.sabPos = 0;

    const opts = options?.processorOptions || {};
    if (opts.sabScope && opts.sabScope.byteLength >= (SAB_RING_LEN + 1) * 4) {
      this.sabRing = new Float32Array(opts.sabScope, 0, SAB_RING_LEN);
      this.sabWriteIdx = new Int32Array(opts.sabScope, SAB_RING_LEN * 4, 1);
    }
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
        case "sustain":
          this.synth.set_sustain?.(Boolean(m.down ?? m.value));
          break;
        case "midiCC":
          if (m.cc === 64) {
            this.synth.set_sustain?.(Number(m.value) >= 64);
          }
          break;
        case "panic":
          if (typeof this.synth.panic === "function") {
            this.synth.panic();
          } else {
            this.synth.reset();
          }
          break;
        case "noteExpression":
          this.synth.set_note_expression?.(
            m.note,
            m.pitchBendSemis ?? 0,
            m.timbre ?? 0,
            m.pressure ?? 0,
          );
          break;
        case "reset": this.synth.reset(); break;
        case "waveform": this.synth.set_waveform(m.value); break;
        case "unison": this.synth.set_unison?.(m.voices, m.detuneCents); break;
        case "filterType": this.synth.set_filter_type?.(m.value); break;
        case "cutoff": this.synth.set_cutoff(m.value); break;
        case "resonance": this.synth.set_resonance(m.value); break;
        case "filterEnvAmt": this.synth.set_filter_env_amount(m.value); break;
        case "lfoRate": this.synth.set_lfo_rate(m.value); break;
        case "lfoDepth": this.synth.set_lfo_depth(m.value); break;
        case "drive": this.synth.set_drive(m.value); break;
        case "delayMix": this.synth.set_delay_mix(m.value); break;
        case "reverbMix": this.synth.set_reverb_mix?.(m.value); break;
        case "reverbDecay": this.synth.set_reverb_decay?.(m.value); break;
        case "chorusMix": this.synth.set_chorus_mix?.(m.value); break;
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

  process(_inputs, outputs, parameters) {
    const out = outputs[0];
    if (!this.synth || !out || out.length === 0) return true;

    if (parameters) {
      const cutoff = parameters.cutoff?.[0];
      if (cutoff !== undefined && cutoff !== this.lastParamCutoff) {
        this.lastParamCutoff = cutoff;
        this.synth.set_cutoff(cutoff);
      }
      const gain = parameters.gain?.[0];
      if (gain !== undefined && gain !== this.lastParamGain) {
        this.lastParamGain = gain;
        this.synth.set_master_gain(gain);
      }
      const drive = parameters.drive?.[0];
      if (drive !== undefined && drive !== this.lastParamDrive) {
        this.lastParamDrive = drive;
        this.synth.set_drive(drive);
      }
    }

    const frames = out[0].length;
    const n = this.synth.render_block(frames);
    this.refreshViews();

    out[0].set(this.viewL.subarray(0, n));
    if (out.length > 1) {
      out[1].set(this.viewR.subarray(0, n));
    }

    if (this.sabRing && this.sabWriteIdx) {
      const ring = this.sabRing;
      const vL = this.viewL;
      const vR = this.viewR;
      let pos = this.sabPos;
      for (let i = 0; i < n; i++) {
        ring[pos] = 0.5 * (vL[i] + vR[i]);
        pos = (pos + 1) & SAB_RING_MASK;
      }
      this.sabPos = pos;
      Atomics.store(this.sabWriteIdx, 0, pos);
    }
    return true;
  }
}

registerProcessor("dsplab-synth-processor", DspLabWorkletProcessor);
