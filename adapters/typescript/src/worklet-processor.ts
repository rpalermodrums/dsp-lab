import { DspLabWasmSynth, type WasmSynthModule } from "./synth.ts";

// Minimal AudioWorklet global declarations for standalone TS compilation
declare class AudioWorkletProcessor {
  readonly port: MessagePort;
  process(inputs: Float32Array[][], outputs: Float32Array[][], parameters: Record<string, Float32Array>): boolean;
}
declare function registerProcessor(name: string, processorCtor: typeof AudioWorkletProcessor): void;

/**
 * Browser WebAudio AudioWorkletProcessor (128-frame render quantum).
 * Receives MIDI/param messages via MessagePort and copies directly from
 * pre-allocated WASM linear memory Float32Array views with zero GC pressure.
 */
export class DspLabWorkletProcessor extends AudioWorkletProcessor {
  private synth: DspLabWasmSynth | null = null;

  constructor(options?: { processorOptions?: { wasmModule?: WasmSynthModule; sampleRate?: number } }) {
    super();
    const mod = options?.processorOptions?.wasmModule;
    if (mod) {
      this.synth = new DspLabWasmSynth(mod, options?.processorOptions?.sampleRate ?? 48_000, 128);
    }

    this.port.onmessage = (ev: MessageEvent) => {
      if (!this.synth) return;
      const msg = ev.data;
      if (msg.type === "noteOn") this.synth.noteOn(msg.note, msg.velocity ?? 0.8);
      else if (msg.type === "noteOff") this.synth.noteOff(msg.note);
      else if (msg.type === "cutoff") this.synth.setCutoff(msg.value);
      else if (msg.type === "resonance") this.synth.setResonance(msg.value);
      else if (msg.type === "drive") this.synth.setDrive(msg.value);
    };
  }

  override process(_inputs: Float32Array[][], outputs: Float32Array[][]): boolean {
    const out = outputs[0];
    if (!this.synth || !out || out.length === 0) return true;

    const frames = out[0].length; // 128 frames in standard WebAudio
    const { left, right } = this.synth.renderBlock(frames);
    out[0].set(left);
    if (out.length > 1) out[1].set(right);
    return true;
  }
}

if (typeof registerProcessor === "function") {
  registerProcessor("dsplab-synth-processor", DspLabWorkletProcessor);
}
