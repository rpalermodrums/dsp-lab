# dsp-lab

A polyglot Digital Signal Processing (DSP) learning lab and audio engine monorepo, built from scratch to explore **real-time vs. offline DSP**, **strict real-time safety**, and **C++20 vs. Rust vs. Python/TypeScript (WASM)** tradeoffs.

Both core engines (`cpp/core/` and `rust/dsp-core/`) are **zero-dependency**, **allocation-free on the audio thread**, and verified to **< 1e-7 sample-level parity** across native, C-ABI FFI, Python, and WebAssembly targets. See [`ROADMAP.md`](ROADMAP.md) for wave history and future explorations.

## Repository Layout

```text
cpp/core/            Pure C++20 DSP library (zero OS/UI/file dependencies + C ABI)
cpp/tests/           Automated C++ DSP verification suite (ctest)
cpp/cli/             Offline synth WAV renderer, non-overwriting FX WAV CLI (dsp_fx_cli) & RT/offline compare lab
cpp/engine/          Standalone native macOS CoreAudio real-time engine (--self-test & interactive)
cpp/plugin/          AU / VST3 / optional CLAP / Standalone polyphonic synth plugin (JUCE 8)
rust/dsp-core/       Pure Rust DSP core + unit tests + zero-allocation RT test harness (rt_no_alloc)
rust/dsp-cli/        Rust 30s 8-voice throughput benchmark
rust/dsp-rt/         Cross-platform standalone real-time audio engine (cpal + SpscRingBuffer + --self-test)
rust/dsp-ffi/        Rust cdylib exposing the identical extern "C" ABI (synth, stereo FX, sample zones)
rust/dsp-wasm/       Rust WebAssembly module with zero-GC linear-memory scratch buffers + FDN reverb/chorus
adapters/python/     Zero-dependency Python FFI adapter (PolySynthEngine, StereoFxEngine, SampleZonePlayer, RenderEngine, ProcessorChain, StreamingWavWriter)
adapters/typescript/ TypeScript WASM wrapper, Node runner & browser AudioWorklet studio demo
presets/             Canonical dsplab.preset/v1 JSON factory presets shared across all targets
```

## Implemented DSP Modules

- **Synthesis, Voice Lifecycle & Expression (`PolySynth`, `PolyBlepOscillator`, `UnisonOscillator`, `Adsr`, `Lfo`, `FixedModMatrix<8>`)**
  - Anti-aliased PolyBLEP Sine/Saw/Square oscillators with 1–7 voice stereo unison (symmetric detune, golden-ratio phase spread, constant-power pan, and 4-lane `SimdFloat4` NEON/SSE2/scalar accumulation in C++).
  - Release-stage-first polyphonic voice stealing with pre-allocated ~3 ms **anti-click fast-kill crossfade** ramps, full **`CC64` sustain-pedal state machine**, deterministic **`panic()`** vs. **`seek_flush()`**, compile-time `FixedModMatrix<8>`, and **MPE per-note expression** (`pitchBendSemis`, `timbre` cutoff offset, `pressure` resonance/gain boost) across C++, Rust, FFI, WASM, Python, and WebMIDI/Browser.
- **2-in/2-out Stereo FX Suite & 8x8 FDN Reverb (`DspEffectProcessor`, `FdnReverb8`, `StereoChorus`, `StereoPhaser`, `LookaheadCompressorLimiter`)**
  - **8x8 Householder Feedback Delay Network (`FdnReverb8`)** reverb with 8 mutually prime pre-allocated delay lines, one-pole high-frequency damping, pre-delay, decay control, and stereo spread.
  - Quadrature LFO `StereoChorus`, 4-stage allpass `StereoPhaser`, and feed-forward stereo `LookaheadCompressorLimiter` (~1.5 ms pre-allocated lookahead brickwall ceiling, optional external sidechain, exact `latency_samples` and `tail_samples` reporting) chained in 2-in/2-out `DspEffectProcessor` (`StereoFxEngine` in Python, `dsp_fx_cli` in C++).
- **Frame-Accurate Sample-Zone Playback (`SampleZoneEngine`, `SampleZonePlayer`)**
  - 16-zone / 16-voice sample-zone engine over exact half-open `[start_frame, end_frame)` intervals with `OneShot` and `Gate` trigger modes, 4-point Hermite pitch-ratio interpolation, ~3 ms anti-click **choke groups**, declared micro-fades (`fade_in_frames`, `fade_out_frames`, zero implicit fades), and explicit `velocity_sensitivity` (`0.0` = fixed unity receiver gain).
- **Filters & Nonlinear / Analog Modeling (`TptSvf`, `LadderFilter`, `OversampledSaturator`, `Oversampler<N>`, `WdfDiodeClipper`)**
  - 12 dB/oct Topology-Preserving Transform State-Variable Filter (`TptSvf`) and 24 dB/oct 4-pole nonlinear ZDF Moog-style `LadderFilter`.
  - Generalized `Oversampler<N>` (`2x`/`4x`), 2x oversampled soft-clipping saturator, and Wave Digital Filter (`WdfDiodeClipper`) passive RC + antiparallel diode clipper.
- **Physical Modeling, Time & Spectral DSP (`KarplusStrongString`, `FractionalDelayLine`, `StereoDelay`, `StftProcessor`)**
  - Plucked-string `KarplusStrongString` waveguide with deterministic noise-burst excitation and one-pole damping.
  - Interpolated stereo delay and zero-allocation overlap-add `StftProcessor` (Spectral Gate, Freeze, Robotize).
- **Composable Graph, Real-Time Hosts & RT Safety (`DspNode`, `Series<A, B>`, `FxChain`, `SpscRingBuffer`, `TripleBuffer`, `dsp-rt`, RTSan)**
  - Rust zero-dependency `DspNode` trait with zero-cost static `Series<A, B>` combinator and dynamic runtime-reorderable `FxChain`.
  - Cross-platform `rust/dsp-rt` (`cpal`) and macOS CoreAudio `cpp/engine/dsp_rt_engine` standalone real-time engines with lock-free command queues, callback jitter/xrun telemetry, and `--self-test` verification.
  - Wait-free `SpscRingBuffer<T, N>` & `TripleBuffer<T>`, Rust `rt_no_alloc` counting-allocator test harness, and C++ `[[clang::nonblocking]]` (`DSPLAB_NONBLOCKING`) + optional Clang RTSan (`-DDSP_LAB_ENABLE_RTSAN=ON`).
- **Polyglot Tooling & Interactive Web Studio**
  - **Python (`adapters/python/`):** `PolySynthEngine` (typed properties, `set_sustain`, `panic`, `seek_flush` + `backend="rust"|"cpp"`), `StereoFxEngine` (2-in/2-out FX + `latency_samples`/`tail_samples`), `SampleZonePlayer` (`[start_frame, end_frame)` + choke groups + `velocity_sensitivity`), offline `RenderEngine`, `ProcessorChain`, `StreamingWavWriter`, and `dsplab.preset/v1` loader.
  - **Browser Demo (`adapters/typescript/web-demo/`):** `AudioWorklet` WASM synth with `SharedArrayBuffer` lock-free oscilloscope (`Atomics` + `COOP`/`COEP` headers, automatic `AnalyserNode` fallback), **8x8 FDN Reverb & Stereo Chorus** controls, **Sustain Hold (`CC64` / Shift)** toggle + Panic, `AudioParam` descriptors, WebMIDI (Notes, CC 64/74/71, Pitch Bend, Aftertouch), interactive **X/Y Expressive Pad**, factory presets, and URL-hash patch sharing.

## Quick Commands

### C++20 Core, Tests, Stereo FX CLI & Standalone CoreAudio Engine

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure

# Optional: enable Clang RealtimeSanitizer (RTSan) gate
cmake -B build-rtsan -G Ninja -DDSP_LAB_ENABLE_RTSAN=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo

# Render a demo synth chord progression to WAV
./build/cpp/cli/dsp_render_cli demo_chord.wav

# Process WAV (or --demo transient burst) through 2-in/2-out StereoFX + 8x8 FDN Reverb (refuses existing output path)
./build/cpp/cli/dsp_fx_cli --demo demo_fx_out.wav

# Compare real-time causal SVF vs. offline zero-phase filtfilt + throughput benchmark
./build/cpp/cli/dsp_offline_compare

# Run the standalone native macOS CoreAudio real-time engine (or --self-test)
./build/cpp/engine/dsp_rt_engine --self-test
./build/cpp/engine/dsp_rt_engine
```

### Audio Plugin (AU / VST3 / Standalone + Optional CLAP)

Requires network access on first configure to fetch JUCE 8 (and `clap-juce-extensions` if CLAP is enabled):

```bash
cmake -B build-plugin -G Ninja -DDSP_LAB_BUILD_PLUGIN=ON -DCMAKE_BUILD_TYPE=Release
# Add -DDSP_LAB_ENABLE_CLAP=ON to also export a .clap plugin
cmake --build build-plugin --parallel
```

### Rust Core, Zero-Alloc RT Harness, FFI, `cpal` RT Engine & 30s Benchmark

```bash
# Run unit tests + rt_no_alloc integration suite, and build release CLI, C-ABI cdylib & cpal RT host
(cd rust && cargo test && cargo build --release -p dsp-cli -p dsp-ffi -p dsp-rt)

# Run cross-platform cpal real-time audio engine self-test (or interactive mode)
./rust/target/release/dsp-rt --self-test

# Run 30s 8-voice throughput benchmark
./rust/target/release/dsp-cli
```

### Python FFI Parity & DSP Quality Suite

```bash
# Ensure C++ and Rust shared libraries are built
cmake --build build-plugin --target dsp_core_shared
(cd rust && cargo build --release -p dsp-ffi)

# Run C++ vs. Rust sample-parity check and full 10-part DSP quality suite (a)-(j)
# (parity, timed chords, presets, chains, WAV, unison, MPE, CC64 sustain/panic, StereoFxEngine/FDN, SampleZonePlayer)
python3 adapters/python/tests/test_adapter.py
python3 adapters/python/tests/test_dsp_quality.py
```

### WASM Build, Node Runner & Browser Studio (`SharedArrayBuffer` + WebMIDI + FDN Reverb + X/Y Pad)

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
