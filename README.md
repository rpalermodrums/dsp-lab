# dsp-lab

A polyglot Digital Signal Processing (DSP) learning lab and audio engine monorepo, built from scratch to explore **real-time vs. offline DSP** and **C++ vs. Rust vs. Python/TypeScript** tradeoffs.

## Architecture

```
cpp/core/       Pure C++20 DSP library (zero OS/UI/file dependencies + C ABI)
cpp/tests/      Automated DSP verification suite (impulse, block invariance, fuzz, SPSC, filtfilt)
cpp/cli/        Offline WAV renderer & Real-Time vs. Offline comparison lab
cpp/engine/     Phase 2: Standalone native macOS CoreAudio real-time engine (lock-free SPSC)
cpp/plugin/     Phase 1: AU / VST3 / Standalone polyphonic synth plugin (JUCE + CMake)
```

Planned phases:
- **Phase 1 (Complete):** C++20 Polyphonic Subtractive Synth (`PolyBLEP` + `TPT SVF` + `ADSR` + `LFO` + 2x Oversampled Drive + Stereo Delay) with custom JUCE UI (live scope, meters, MIDI keyboard).
- **Phase 2 (Complete):** Standalone native CoreAudio Real-Time Engine (`dsp_rt_engine`) + Offline vs. Real-Time Comparison CLI (`dsp_offline_compare`).
- **Phase 3 (Next):** Rust port (`nih-plug` + `cpal`) comparing compile-time thread safety, SIMD ergonomics, and lock-free design.
- **Phase 4:** Python (`nanobind` / `PyO3` zero-copy NumPy) & TypeScript (WASM `AudioWorklet` / `napi-rs`) adapters over the core.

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
cmake -B build-plugin -G Ninja -DDSP_LAB_BUILD_PLUGIN=ON
cmake --build build-plugin
```
