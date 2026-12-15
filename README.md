# dsp-lab

A polyglot Digital Signal Processing (DSP) learning lab and audio engine monorepo, built from scratch to explore **real-time vs. offline DSP**, **strict real-time safety**, and **C++20 vs. Rust vs. Python/TypeScript (WASM)** tradeoffs.

Both core engines (`cpp/core/` and `rust/dsp-core/`) are **zero-dependency**, **allocation-free on the audio thread**, and verified to **< 1e-7 sample-level parity** across native, C-ABI FFI, Python, and WebAssembly targets. See [`ROADMAP.md`](ROADMAP.md) for wave history and future explorations.

## Repository Layout

```text
cpp/core/            Pure C++20 DSP library (zero OS/UI/file dependencies + C ABI)
cpp/tests/           Automated C++ DSP verification suite (ctest)
cpp/cli/             Offline WAV renderer & Real-Time vs. Offline comparison lab
cpp/engine/          Standalone native macOS CoreAudio real-time engine
cpp/plugin/          AU / VST3 / optional CLAP / Standalone polyphonic synth plugin (JUCE 8)
rust/dsp-core/       Pure Rust DSP core + unit tests + zero-allocation RT test harness
rust/dsp-cli/        Rust 30s 8-voice throughput benchmark
rust/dsp-ffi/        Rust cdylib exposing the identical extern "C" ABI
rust/dsp-wasm/       Rust WebAssembly module with zero-GC linear-memory scratch buffers
adapters/python/     Zero-dependency Python FFI adapter (RenderEngine, ProcessorChain, StreamingWavWriter)
adapters/typescript/ TypeScript WASM wrapper, Node runner & browser AudioWorklet studio demo
presets/             Canonical dsplab.preset/v1 JSON factory presets shared across all targets
```

## Implemented DSP Modules

- **Synthesis & Expression (`PolySynth`, `PolyBlepOscillator`, `UnisonOscillator`, `Adsr`, `Lfo`, `FixedModMatrix<8>`)**
  - Anti-aliased PolyBLEP Sine/Saw/Square oscillators with 1–7 voice stereo unison (symmetric detune, golden-ratio phase spread, constant-power pan, and 4-lane `SimdFloat4` NEON/SSE2/scalar accumulation in C++).
  - Release-stage-first polyphonic voice stealing, compile-time `FixedModMatrix<8>`, and **MPE per-note expression** (`pitchBendSemis`, `timbre` cutoff offset, `pressure` resonance/gain boost) exposed across C++, Rust, FFI, WASM, Python, and WebMIDI/Browser.
- **Filters & Nonlinear / Analog Modeling (`TptSvf`, `LadderFilter`, `OversampledSaturator`, `Oversampler<N>`, `WdfDiodeClipper`)**
  - 12 dB/oct Topology-Preserving Transform State-Variable Filter (`TptSvf`) and 24 dB/oct 4-pole nonlinear ZDF Moog-style `LadderFilter`.
  - Generalized `Oversampler<N>` (`2x`/`4x`), 2x oversampled soft-clipping saturator, and Wave Digital Filter (`WdfDiodeClipper`) passive RC + antiparallel diode clipper.
- **Physical Modeling, Time & Spectral DSP (`KarplusStrongString`, `FractionalDelayLine`, `StereoDelay`, `StftProcessor`)**
  - Plucked-string `KarplusStrongString` waveguide with deterministic noise-burst excitation and one-pole damping.
  - Interpolated stereo delay and zero-allocation overlap-add `StftProcessor` (Spectral Gate, Freeze, Robotize).
- **Composable Graph & Real-Time Safety (`DspNode`, `Series<A, B>`, `FxChain`, `SpscRingBuffer`, `TripleBuffer`, RTSan)**
  - Rust zero-dependency `DspNode` trait with zero-cost static `Series<A, B>` combinator and dynamic runtime-reorderable `FxChain`.
  - Wait-free `SpscRingBuffer<T, N>` & `TripleBuffer<T>`, Rust `rt_no_alloc` counting-allocator test harness, and C++ `[[clang::nonblocking]]` (`DSPLAB_NONBLOCKING`) + optional Clang RTSan (`-DDSP_LAB_ENABLE_RTSAN=ON`).
- **Polyglot Tooling & Interactive Web Studio**
  - **Python (`adapters/python/`):** `PolySynthEngine` (typed properties + `backend="rust"|"cpp"`), offline `RenderEngine` (timed MIDI + parameter automation), `ProcessorChain`, `StreamingWavWriter`, and `dsplab.preset/v1` loader.
  - **Browser Demo (`adapters/typescript/web-demo/`):** `AudioWorklet` WASM synth with `SharedArrayBuffer` lock-free oscilloscope (`Atomics` + `COOP`/`COEP` headers, automatic `AnalyserNode` fallback), `AudioParam` descriptors, WebMIDI (Notes, CC 74/71, Pitch Bend, Aftertouch), interactive **X/Y Expressive Pad**, factory presets, and URL-hash patch sharing.

## Quick Commands

### C++20 Core, Tests, Benchmarks & Standalone CoreAudio Engine

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure

# Optional: enable Clang RealtimeSanitizer (RTSan) gate
cmake -B build-rtsan -G Ninja -DDSP_LAB_ENABLE_RTSAN=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo

# Render a demo synth chord progression to WAV
./build/cpp/cli/dsp_render_cli demo_chord.wav

# Compare real-time causal SVF vs. offline zero-phase filtfilt + throughput benchmark
./build/cpp/cli/dsp_offline_compare

# Run the standalone native macOS CoreAudio real-time engine
./build/cpp/engine/dsp_rt_engine
```

### Audio Plugin (AU / VST3 / Standalone + Optional CLAP)

Requires network access on first configure to fetch JUCE 8 (and `clap-juce-extensions` if CLAP is enabled):

```bash
cmake -B build-plugin -G Ninja -DDSP_LAB_BUILD_PLUGIN=ON -DCMAKE_BUILD_TYPE=Release
# Add -DDSP_LAB_ENABLE_CLAP=ON to also export a .clap plugin
cmake --build build-plugin --parallel
```

### Rust Core, Zero-Alloc RT Harness, FFI & 30s Throughput Benchmark

```bash
# Run unit tests + rt_no_alloc integration suite, and build release CLI & C-ABI cdylib
(cd rust && cargo test && cargo build --release -p dsp-cli -p dsp-ffi)

# Run 30s 8-voice throughput benchmark
./rust/target/release/dsp-cli
```

### Python FFI Parity & DSP Quality Suite

```bash
# Ensure C++ and Rust shared libraries are built
cmake --build build-plugin --target dsp_core_shared
(cd rust && cargo build --release -p dsp-ffi)

# Run C++ vs. Rust sample-parity check and full DSP quality suite (presets, automation, chains, WAV, unison, MPE)
python3 adapters/python/tests/test_adapter.py
python3 adapters/python/tests/test_dsp_quality.py
```

### WASM Build, Node Runner & Browser Studio (`SharedArrayBuffer` + WebMIDI + X/Y Pad)

```bash
# Build WASM packages for Node and Browser
(cd rust/dsp-wasm && wasm-pack build --target nodejs --out-dir ../../adapters/typescript/pkg-node)
(cd rust/dsp-wasm && wasm-pack build --target web --out-dir ../../adapters/typescript/web-demo/pkg-web)

# Run TypeScript zero-GC WASM Node test
node adapters/typescript/src/demo-node.ts

# Launch the cross-origin-isolated browser demo (COOP/COEP for SharedArrayBuffer scopes)
node adapters/typescript/web-demo/serve.mjs
# Open http://127.0.0.1:8787 in a Chromium/WebMIDI-capable browser
```
