export type WaveformName = "sine" | "saw" | "square";

export interface WasmSynthModule {
  memory: WebAssembly.Memory;
  WasmPolySynth: new (sampleRate: number, maxBlockSize: number) => WasmPolySynthInstance;
}

export interface WasmPolySynthInstance {
  free(): void;
  reset(): void;
  note_on(midiNote: number, velocity: number): void;
  note_off(midiNote: number): void;
  set_sustain?(down: boolean): void;
  panic?(): void;
  set_note_expression?(
    midiNote: number,
    pitchBendSemis: number,
    timbre: number,
    pressure: number,
  ): void;
  set_waveform(wf: number): void;
  set_filter_type?(filterType: number): void;
  set_unison?(voices: number, detuneCents: number): void;
  set_cutoff(hz: number): void;
  set_resonance(q: number): void;
  set_drive(drive: number): void;
  set_reverb_mix?(mix: number): void;
  set_reverb_decay?(decay: number): void;
  set_chorus_mix?(mix: number): void;
  out_l_ptr(): number;
  out_r_ptr(): number;
  max_block_size(): number;
  render_block(numFrames: number): number;
}

/**
 * Zero-GC TypeScript wrapper around the Rust WASM PolySynth.
 * Caches Float32Array views directly into WASM linear memory so AudioWorklet.process()
 * never triggers JavaScript heap allocations.
 */
export class DspLabWasmSynth {
  private readonly mod: WasmSynthModule;
  private readonly synth: WasmPolySynthInstance;
  private readonly maxBlock: number;
  private cachedBuffer: ArrayBufferLike | null = null;
  private viewL!: Float32Array;
  private viewR!: Float32Array;

  constructor(mod: WasmSynthModule, sampleRate = 48_000, maxBlockSize = 128) {
    this.mod = mod;
    this.maxBlock = maxBlockSize;
    this.synth = new mod.WasmPolySynth(sampleRate, maxBlockSize);
    this.refreshViews();
  }

  private refreshViews(): void {
    const buf = this.mod.memory.buffer;
    if (buf !== this.cachedBuffer) {
      this.cachedBuffer = buf;
      this.viewL = new Float32Array(buf, this.synth.out_l_ptr(), this.maxBlock);
      this.viewR = new Float32Array(buf, this.synth.out_r_ptr(), this.maxBlock);
    }
  }

  noteOn(midiNote: number, velocity = 0.8): void {
    this.synth.note_on(midiNote, velocity);
  }

  noteOff(midiNote: number): void {
    this.synth.note_off(midiNote);
  }

  setSustain(down: boolean): void {
    this.synth.set_sustain?.(down);
  }

  panic(): void {
    if (this.synth.panic) {
      this.synth.panic();
    } else {
      this.synth.reset();
    }
  }

  setNoteExpression(
    midiNote: number,
    pitchBendSemis: number,
    timbre: number,
    pressure: number,
  ): void {
    this.synth.set_note_expression?.(midiNote, pitchBendSemis, timbre, pressure);
  }

  setWaveform(wf: WaveformName): void {
    const map: Record<WaveformName, number> = { sine: 0, saw: 1, square: 2 };
    this.synth.set_waveform(map[wf]);
  }

  setUnison(voices: number, detuneCents: number): void {
    this.synth.set_unison?.(voices, detuneCents);
  }

  setFilterType(type: number): void {
    this.synth.set_filter_type?.(type);
  }

  setCutoff(hz: number): void {
    this.synth.set_cutoff(hz);
  }

  setResonance(q: number): void {
    this.synth.set_resonance(q);
  }

  setDrive(drive: number): void {
    this.synth.set_drive(drive);
  }

  setReverbMix(mix: number): void {
    this.synth.set_reverb_mix?.(mix);
  }

  setReverbDecay(decay: number): void {
    this.synth.set_reverb_decay?.(decay);
  }

  setChorusMix(mix: number): void {
    this.synth.set_chorus_mix?.(mix);
  }

  renderBlock(numFrames = 128): { left: Float32Array; right: Float32Array; frames: number } {
    const frames = this.synth.render_block(numFrames);
    this.refreshViews();
    return {
      left: this.viewL.subarray(0, frames),
      right: this.viewR.subarray(0, frames),
      frames,
    };
  }

  dispose(): void {
    this.synth.free();
  }
}
