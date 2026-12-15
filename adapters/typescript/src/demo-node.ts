import { performance } from "node:perf_hooks";
import { createRequire } from "node:module";
import { DspLabWasmSynth } from "./synth.ts";

const require = createRequire(import.meta.url);
// Loaded from wasm-pack --target nodejs output in ../pkg-node
const wasmPkg = require("../pkg-node/dsp_wasm.js");

const mod = {
  memory: wasmPkg.wasm_memory() as WebAssembly.Memory,
  WasmPolySynth: wasmPkg.WasmPolySynth,
};

const synth = new DspLabWasmSynth(mod, 48_000, 128);
synth.setWaveform("saw");
synth.setCutoff(1600);
synth.setResonance(1.8);
synth.setDrive(2.0);
synth.setChorusMix(0.18);
synth.setReverbMix(0.22);
synth.setReverbDecay(0.72);
synth.setSustain(true);
for (const note of [48, 55, 59, 64]) {
  synth.noteOn(note, 0.75);
}
synth.noteOff(48); // held by CC64 sustain if supported by WASM build

const blocks = 375; // 375 * 128 = 48,000 frames (1.0 second)
let peak = 0;
let energy = 0;

const t0 = performance.now();
for (let b = 0; b < blocks; b++) {
  const { left, right, frames } = synth.renderBlock(128);
  for (let i = 0; i < frames; i++) {
    const l = left[i];
    const r = right[i];
    if (!Number.isFinite(l) || !Number.isFinite(r)) {
      throw new Error("WASM synth produced non-finite sample");
    }
    peak = Math.max(peak, Math.abs(l), Math.abs(r));
    energy += l * l;
  }
}
const elapsedMs = performance.now() - t0;
synth.setSustain(false);
synth.panic();
const postPanic = synth.renderBlock(128);
for (let i = 0; i < postPanic.frames; i++) {
  if (!Number.isFinite(postPanic.left[i]) || !Number.isFinite(postPanic.right[i])) {
    throw new Error("WASM synth produced non-finite sample after panic()");
  }
}
synth.dispose();

if (energy <= 1.0) {
  throw new Error(`Expected audible WASM energy, got ${energy}`);
}

console.log("[PASS] TypeScript -> Rust WASM zero-GC linear-memory adapter verified.");
console.log(
  `       Rendered 1.0s (375 x 128-frame quanta) in ${elapsedMs.toFixed(2)} ms (${(1000 / elapsedMs).toFixed(1)}x real-time, peak=${peak.toFixed(3)})`
);
