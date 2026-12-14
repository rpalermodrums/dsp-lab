# dsp-lab

A polyglot Digital Signal Processing (DSP) learning lab and audio engine monorepo, built from scratch to explore **real-time vs. offline DSP** and **C++ vs. Rust vs. Python/TypeScript** tradeoffs.

## Architecture

```
cpp/core/            Pure C++20 DSP library (zero OS/UI/file dependencies + C ABI)
cpp/tests/           Automated C++ DSP verification suite
cpp/cli/             Offline WAV renderer & Real-Time vs. Offline comparison lab
cpp/engine/          Phase 2: Standalone native macOS CoreAudio real-time engine
cpp/plugin/          Phase 1: AU / VST3 / Standalone polyphonic synth plugin (JUCE + CMake)
rust/dsp-core/       Phase 3: Pure Rust port of the DSP core + unit tests
rust/dsp-cli/        Phase 3: Rust 30s 8-voice throughput benchmark
rust/dsp-ffi/        Phase 3: Rust cdylib exposing the identical extern "C" ABI
rust/dsp-wasm/       Phase 4: Rust WebAssembly module with zero-GC linear-memory scratch buffers
adapters/python/     Phase 4a: Zero-copy Python FFI adapter (supports both Rust & C++ backends)
adapters/typescript/ Phase 4b: TypeScript WASM wrapper + browser AudioWorkletProcessor + Node runner
```

All 4 phases are implemented and verified:
- **Phase 1:** C++20 Polyphonic Subtractive Synth (`PolyBLEP` + `TPT SVF` + `ADSR` + `LFO` + 2x Oversampled Drive + Stereo Delay) with custom JUCE UI (live scope, meters, MIDI keyboard).
- **Phase 2:** Standalone native CoreAudio Real-Time Engine (`dsp_rt_engine`) + Offline vs. Real-Time Comparison CLI (`dsp_offline_compare`).
- **Phase 3:** Rust port (`dsp-core`, `dsp-cli`, `dsp-ffi`) verified to within `8.94e-08` sample parity against C++20.
- **Phase 4:** Python zero-copy FFI adapter (`backend="rust"` or `"cpp"`) & TypeScript WASM zero-GC linear-memory adapter (`AudioWorklet` + Node).

## Quick Start (Core + Tests + CLIs + Standalone CoreAudio Engine)

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure

# Render a demo synth chord progression to WAV
./build/cpp/cli/dsp_render_cli demo_chord.wav

# Compare real-time causal SVF vs. offline zero-phase filtfilt + measure throughput
./build/cpp/cli/dsp_offline_compare

# Run the standalone native CoreAudio real-time engine
./build/cpp/engine/dsp_rt_engine
```

## Building the Audio Plugin (AU / VST3 / Standalone)

Requires network access on the first configure to fetch JUCE 8 via CMake `FetchContent`:

```bash
cmake -B build-plugin -G Ninja -DDSP_LAB_BUILD_PLUGIN=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-plugin --parallel
```

## Phase 3 & 4: Rust, Python FFI, and TypeScript / WASM

```bash
# Rust tests, C-ABI cdylib, and 30s throughput benchmark
(cd rust && cargo test && cargo build --release -p dsp-cli -p dsp-ffi)
./rust/target/release/dsp-cli

# Python adapter (tests both Rust and C++ backends + sample-level parity)
cmake --build build-plugin --target dsp_core_shared
python3 adapters/python/tests/test_adapter.py

# TypeScript / WASM zero-GC linear-memory adapter
(cd rust/dsp-wasm && wasm-pack build --target nodejs --out-dir ../../adapters/typescript/pkg-node)
node adapters/typescript/src/demo-node.ts
```
