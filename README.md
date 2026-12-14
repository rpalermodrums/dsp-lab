# dsp-lab

A polyglot Digital Signal Processing (DSP) learning lab and audio engine monorepo, built from scratch to explore **real-time vs. offline DSP** and **C++ vs. Rust vs. Python/TypeScript** tradeoffs.

## Architecture

```
cpp/core/       Pure C++20 DSP library (zero OS/UI/file dependencies + C ABI)
cpp/tests/      Automated DSP verification suite (impulse, block invariance, fuzz)
cpp/cli/        Offline WAV renderer & deterministic harness
cpp/plugin/     Phase 1: AU / VST3 / Standalone polyphonic synth plugin (JUCE + CMake)
```

Planned phases:
- **Phase 1 (Current):** C++20 Polyphonic Subtractive Synth (`PolyBLEP` + `TPT SVF` + `ADSR` + Stereo Fractional Delay) as a JUCE plugin + pure core + automated tests.
- **Phase 2:** C++ Standalone Real-Time Engine (`miniaudio`/CoreAudio) + Offline Batch CLI (causal IIR vs. zero-phase offline filtering & throughput benchmarks).
- **Phase 3:** Rust port (`nih-plug` + `cpal`) comparing compile-time thread safety, SIMD ergonomics, and lock-free design.
- **Phase 4:** Python (`nanobind` / `PyO3` zero-copy NumPy) & TypeScript (WASM `AudioWorklet` / `napi-rs`) adapters over the core.

## Quick Start (Core + Tests + Offline WAV CLI)

```bash
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure

# Render a demo synth chord progression to WAV
./build/cpp/cli/dsp_render_cli demo_chord.wav
```

## Building the Audio Plugin (AU / VST3 / Standalone)

Requires network access on the first configure to fetch JUCE 8 via CMake `FetchContent`:

```bash
cmake -B build-plugin -G Ninja -DDSP_LAB_BUILD_PLUGIN=ON
cmake --build build-plugin
```
