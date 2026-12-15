# dsp-lab Roadmap

This roadmap organizes open-source DSP architecture patterns researched across C++20 synthesizers, Rust audio crates, Python audio/ML tooling, and WebAudio/WASM ecosystems into three actionable waves for `dsp-lab`.

All waves preserve `dsp-lab`'s core invariants:
- **Zero-dependency DSP cores** (`cpp/core/` and `rust/dsp-core/` baseline remain free of OS, UI, and file I/O dependencies, with optional features or separate crates for extensions).
- **Strict real-time safety** (zero heap allocations, locks, or syscalls on audio threads).
- **Cross-language sample parity** between C++20 and Rust across native, FFI, Python, and WASM targets.

---

## Wave 1 — Executing Now (Foundational Synth, RT Safety, Presets & Polyglot Tooling)

| Item | Scope & Target | Inspiring OSS Projects | Concrete Deliverables |
| --- | --- | --- | --- |
| **Zero-Allocation `FixedModMatrix`** | `cpp/core/`, `rust/dsp-core/` | **Surge XT** (`sst-basic-blocks::mod_matrix::FixedMatrix`), **Vital** | Compile-time-sized `FixedModMatrix<8>` routing `ModSource` (`Env`, `Lfo`, `Velocity`) to `ModDest` (`Cutoff`, `Resonance`, `Drive`, `Gain`) with bipolar depth, POD layout, and zero heap allocations. |
| **4-Pole Nonlinear ZDF `LadderFilter`** | `cpp/core/`, `rust/dsp-core/`, C-ABI / FFI / WASM | **Surge XT** (`sst-filters`), **Odin 2**, **ChowDSP** (`chowdsp_utils`) | 4-pole Moog-style zero-delay-feedback ladder filter with Mystran cheap-nonlinear `tanh` stages and denormal protection alongside `TptSvf`, selectable via `FilterType` (`SvfLowpass = 0`, `Ladder24dB = 1`, `ParamId = 15`). |
| **Release-Stage-First Voice Stealing** | `cpp/core/`, `rust/dsp-core/` | **Surge XT** (`sst-voicemanager`), **Odin 2** | Upgrade `PolySynth::note_on` allocation to prefer idle voices, then voices in the `Release` stage with the lowest envelope level, then oldest active voice—reducing audible clicks on resonant polyphonic patches. |
| **Rust RT Zero-Allocation Test Harness** | `rust/dsp-core/tests/rt_no_alloc.rs` | **`assert_no_alloc`**, **`nih-plug`** (`assert_process_allocs`), **`knyst`** | Zero-dependency custom counting `#[global_allocator]` integration test asserting **0 heap allocations** across `PolySynth::process`, `note_on`/`note_off`, `set_params`, `LadderFilter::process_sample`, and `StftProcessor::process_block`. |
| **Unified Cross-Target JSON Presets** | `presets/*.json`, Python, Browser Web Demo | **WAM 2.0** (`getState`/`setState`), **Cmajor** (`.cmajorpatch`), **Surge XT**, **Odin 2**, **ChowDSP** | Canonical `dsplab.preset/v1` JSON schema shared across C++, Rust, Python, and TypeScript/WASM, shipped with 4 factory presets (`warm_pad.json`, `acid_lead.json`, `glass_freeze.json`, `detuned_brass.json`). |
| **Python `RenderEngine` + DSP Quality Regression Suite** | `adapters/python/` | **DawDreamer** (`RenderEngine`), **Elementary Audio**, **Faust** headless CI | Offline `RenderEngine` accepting timed MIDI note events and block-wise parameter automation curves across `backend="rust"` and `backend="cpp"`, paired with `test_dsp_quality.py` verifying cross-backend parity, finite bounds, and factory preset loading. |
| **Browser WebMIDI + URL-Hash Patch Sharing + `AudioParam` Descriptors** | `adapters/typescript/web-demo/` | **Casey Primozic's `web-synth`** (WebMIDI), **WAM 2.0** (`parameterDescriptors`), **Cmajor** | Expose `static get parameterDescriptors()` (`cutoff`, `gain`, `drive`) in `worklet.js`; add `navigator.requestMIDIAccess()` (Notes + CC 74/71), factory preset selector, `FilterType` toggle, and Base64 `#patch=...` URL-hash sharing in `index.html`. |

---

## Wave 2 — Next (SIMD Unison, Dual-Language CLAP Plugins, CI Gates & Native Python/Web Performance)

| Item | Scope & Target | Inspiring OSS Projects | Concrete Deliverables |
| --- | --- | --- | --- |
| **In-Oscillator Unison & 4-Lane SIMD** | `cpp/core/`, `rust/dsp-core/` | **Vital** (`poly_float`), **Surge XT** (`sst-basic-blocks`), **ChowDSP** (`xsimd`), **`fundsp`** (`BufferArray` + `wide::f32x8`), **`nih-plug`** (`Buffer::iter_blocks`) | Add 1–8 voice unison (detune, phase spread, constant-power stereo pan) inside `PolyBlepOscillator`; introduce a thin 4-lane `SimdFloat4` wrapper (NEON/SSE2/scalar) in C++ and an optional `wide`-backed `simd` Cargo feature + fixed 64-sample planar chunk processing in Rust (`2×f32x4` / `f32x8` for all 8 voices). |
| **CLAP / VST3 Dual-Language Plugin Comparison** | `cpp/plugin/`, `rust/dsp-plugin/` | **`clap-juce-extensions`**, **`nih-plug`** (`nih_plug_egui` / `nih_plug_vizia`, `cargo-nih-plug`), **Surge XT** | Add `clap-juce-extensions` to the JUCE 8 CMake target to export `.clap` alongside AU/VST3, and add a `rust/dsp-plugin` crate using `nih-plug` to benchmark C++20/JUCE 8 vs. Rust/`nih-plug` on binary size, DAW CPU load, UI frame timing, and CLAP ergonomics. |
| **Clang RTSan CI Gate & Lock-Free Telemetry Bus** | `cpp/tests/`, `rust/` | **Clang RTSan** (`-fsanitize=realtime`, `[[clang::nonblocking]]`), **DaisySP** (caller-owned buffers), **`rtrb`**, **`triple_buffer`** | Annotate C++ audio render entrypoints with `[[clang::nonblocking]]` and run Catch2/ctest under `-fsanitize=realtime -Wfunction-effects` in CI; standardize Rust host/plugin cross-thread I/O on `rtrb` (ordered events/scopes) and `triple_buffer` (latest-value snapshots). |
| **`PyO3` / `maturin` Native Python Wheels & Chainable Pipelines** | `adapters/python/` | **Spotify `pedalboard`** (`Pedalboard([...])`, GIL release, streaming I/O), **`PyO3`** / **`rust-numpy`**, **`nanobind`** | Add a `PyO3` + `rust-numpy` extension (releasing the GIL via `py.allow_threads`) built with `maturin` for typed property access (`synth.cutoff_hz = 1200`), composable effect chains, and O(1)-memory chunked WAV/FLAC streaming while retaining the `ctypes` C-ABI parity test. |
| **WASM SIMD128 & `SharedArrayBuffer` Lock-Free Browser Scopes** | `rust/dsp-wasm/`, `adapters/typescript/web-demo/` | **Casey Primozic's `web-synth`** (SIMD128, `wasm-opt`, SAB + `Atomics`), **WAM 2.0** | Compile `dsp-wasm` with `-C target-feature=+simd128` + `wasm-opt -O3`; stream oscilloscope/FFT telemetry from `AudioWorklet` to the UI thread via a `SharedArrayBuffer` lock-free ring buffer (adding `COOP`/`COEP` headers in `serve.mjs` with automatic `MessagePort` fallback) and add sample-offset event timestamps. |

---

## Wave 3 — Exploratory (Modular Graph, Cross-Platform RT Engine, WDF & Expressive Polyphony)

| Item | Scope & Target | Inspiring OSS Projects | Concrete Deliverables |
| --- | --- | --- | --- |
| **Composable `DspNode` Audio Graph** | `rust/dsp-core/`, `cpp/core/` | **`fundsp`** (`AudioNode` static combinators + `AudioUnit` type erasure), **`knyst`** (`Graph`/`Gen` with nested sub-graphs & 1-block feedback), **Elementary Audio** | Define a zero-dependency `DspNode` trait/concept (`prepare`, `reset`, `process_block`) across oscillator, filters, saturator, delay, and STFT blocks, enabling both zero-cost compile-time pipelines and dynamic runtime FX reordering. |
| **Cross-Platform Rust Standalone RT Engine (`cpal`)** | `rust/dsp-rt/` | **`cpal`**, **`nih_plug_standalone`**, **`rtrb`**, **`triple_buffer`** | Add a `rust/dsp-rt` crate targeting CoreAudio, WASAPI, ALSA, and JACK as a cross-platform counterpart to macOS-only `cpp/engine/dsp_rt_engine`. |
| **Large-Window Spectral Backend (`realfft`)** | `rust/dsp-core/` | **`realfft`** (`make_*_buffer` + `process_with_scratch`) | Optional Cargo feature behind `StftProcessor` using pre-allocated real-to-complex FFTs (`N/2 + 1` bins, ~2× faster, zero allocations) for 1024/2048-pt spectral windows while retaining the zero-dep radix-2 fallback for exact C++ bit-parity. |
| **WDF Analog Modeling & Generalized Oversampling** | `cpp/core/`, `rust/dsp-core/` | **ChowDSP** (`chowdsp_wdf`, `chowdsp_utils`), **Odin 2**, **DaisySP** | Reusable 2x/4x/8x oversampling wrapper plus Wave Digital Filter (WDF) circuit models (e.g., diode clipper, K35/diode ladder, passive tone stack) and caller-owned buffer physical modeling blocks (Karplus-Strong / modal). |
| **MPE & CLAP Polyphonic Modulation** | `cpp/core/`, `cpp/plugin/`, `rust/dsp-core/`, `rust/dsp-plugin/` | **Surge XT** (`sst-voicemanager`), **`clap-juce-extensions`** (`supportsPolyphonicModulation`), **`nih-plug`** | Explicit per-note IDs in `VoiceManager` wired into `FixedModMatrix` + anti-click 2–5 ms fast-kill ramps, enabling non-destructive per-voice CLAP polyphonic modulation and MPE slide/pressure/pitch-bend across both JUCE and `nih-plug`. |

---

## Unified Preset Schema (`dsplab.preset/v1`)

Factory presets live in [`presets/`](presets/) and share a single flat, numeric JSON structure so C++, Rust, Python, and TypeScript/WASM can load and serialize patches without lossy translation:

```json
{
  "schema": "dsplab.preset/v1",
  "name": "Warm Pad",
  "params": {
    "waveform": 1,
    "filter_type": 0,
    "cutoff_hz": 1150.0,
    "resonance_q": 1.2,
    "filter_env_amount": 0.35,
    "lfo_rate_hz": 0.35,
    "lfo_depth": 0.28,
    "drive": 1.6,
    "attack_sec": 0.45,
    "decay_sec": 0.6,
    "sustain_level": 0.8,
    "release_sec": 1.2,
    "delay_time_sec": 0.38,
    "delay_feedback": 0.42,
    "delay_mix": 0.35,
    "master_gain": 0.35,
    "spectral_mode": 0,
    "spectral_threshold": 0.05,
    "spectral_mix": 0.0
  }
}
```

- `waveform`: `0` = Sine, `1` = Saw, `2` = Square
- `filter_type`: `0` = TPT SVF 12dB, `1` = ZDF Ladder 24dB
- `spectral_mode`: `0` = Off (zero latency), `1` = Spectral Gate, `2` = Spectral Freeze, `3` = Robotize
