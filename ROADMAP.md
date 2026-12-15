# dsp-lab Roadmap

This roadmap organizes open-source DSP architecture patterns researched across C++20 synthesizers, Rust audio crates, Python audio/ML tooling, and WebAudio/WASM ecosystems into three waves for `dsp-lab`, plus remaining future explorations.

All waves preserve `dsp-lab`'s core invariants:
- **Zero-dependency DSP cores** (`cpp/core/` and `rust/dsp-core/` baseline remain free of OS, UI, and file I/O dependencies, with optional features or separate targets for extensions).
- **Strict real-time safety** (zero heap allocations, locks, or syscalls on audio threads).
- **Cross-language sample parity** between C++20 and Rust across native, FFI, Python, and WASM targets.

---

## Wave 1 — Completed (Foundational Synth, RT Safety, Presets & Polyglot Tooling)

| Status | Item | Scope & Target | Inspiring OSS Projects | Delivered |
| :---: | --- | --- | --- | --- |
| Done | **Zero-Allocation `FixedModMatrix`** | `cpp/core/`, `rust/dsp-core/` | **Surge XT** (`sst-basic-blocks::mod_matrix::FixedMatrix`), **Vital** | Compile-time-sized `FixedModMatrix<8>` routing `ModSource` (`Env`, `Lfo`, `Velocity`) to `ModDest` (`Cutoff`, `Resonance`, `Drive`, `Gain`) with bipolar depth, POD layout, and zero heap allocations. |
| Done | **4-Pole Nonlinear ZDF `LadderFilter`** | `cpp/core/`, `rust/dsp-core/`, C-ABI / FFI / WASM | **Surge XT** (`sst-filters`), **Odin 2**, **ChowDSP** (`chowdsp_utils`) | 4-pole Moog-style zero-delay-feedback ladder filter with Mystran cheap-nonlinear `tanh` stages and denormal protection alongside `TptSvf`, selectable via `FilterType` (`SvfLowpass = 0`, `Ladder24dB = 1`, `ParamId = 15`). |
| Done | **Release-Stage-First Voice Stealing** | `cpp/core/`, `rust/dsp-core/` | **Surge XT** (`sst-voicemanager`), **Odin 2** | Upgraded `PolySynth::note_on` allocation to prefer idle voices, then voices in the `Release` stage with the lowest envelope level, then oldest active voice—reducing clicks on resonant polyphonic patches. |
| Done | **Rust RT Zero-Allocation Test Harness** | `rust/dsp-core/tests/rt_no_alloc.rs` | **`assert_no_alloc`**, **`nih-plug`** (`assert_process_allocs`), **`knyst`** | Zero-dependency custom counting `#[global_allocator]` integration test asserting **0 heap allocations** across `PolySynth::process`, `note_on`/`note_off`, `set_params`, `LadderFilter::process_sample`, and `StftProcessor::process_block`. |
| Done | **Unified Cross-Target JSON Presets** | `presets/*.json`, Python, Browser Web Demo | **WAM 2.0** (`getState`/`setState`), **Cmajor** (`.cmajorpatch`), **Surge XT**, **Odin 2**, **ChowDSP** | Canonical `dsplab.preset/v1` JSON schema shared across C++, Rust, Python, and TypeScript/WASM, shipped with 4 factory presets (`warm_pad.json`, `acid_lead.json`, `glass_freeze.json`, `detuned_brass.json`). |
| Done | **Python `RenderEngine` + DSP Quality Regression Suite** | `adapters/python/` | **DawDreamer** (`RenderEngine`), **Elementary Audio**, **Faust** headless CI | Offline `RenderEngine` accepting timed MIDI note events and block-wise parameter automation curves across `backend="rust"` and `backend="cpp"`, paired with `test_dsp_quality.py` verifying cross-backend parity, finite bounds, and factory preset loading. |
| Done | **Browser WebMIDI + URL-Hash Patch Sharing + `AudioParam` Descriptors** | `adapters/typescript/web-demo/` | **Casey Primozic's `web-synth`** (WebMIDI), **WAM 2.0** (`parameterDescriptors`), **Cmajor** | Exposed `static get parameterDescriptors()` (`cutoff`, `gain`, `drive`) in `worklet.js`; added `navigator.requestMIDIAccess()` (Notes + CC 74/71), factory preset selector, `FilterType` toggle, and Base64 `#patch=...` URL-hash sharing in `index.html`. |

---

## Wave 2 — Completed (SIMD Unison, RTSan, Optional CLAP, Wait-Free Primitives, Python Pipelines & SAB Scopes)

| Status | Item | Scope & Target | Inspiring OSS Projects | Delivered |
| :---: | --- | --- | --- | --- |
| Done | **4-Lane SIMD & Stereo Unison** | `cpp/core/`, `rust/dsp-core/`, C-ABI / FFI / WASM | **Vital** (`poly_float`), **Surge XT** (`sst-basic-blocks`), **ChowDSP** (`xsimd`), **`fundsp`**, **`nih-plug`** | Added portable 4-lane `SimdFloat4` (ARM NEON / SSE2 / scalar) in C++, 1–7 voice `UnisonOscillator` with symmetric detune, golden-ratio phase spread, and constant-power stereo panning in C++ and Rust (preserving bit-exact 1-voice parity), plus Rust 64-sample planar `PolySynth::process_chunked` and C-ABI params `16`/`17`. |
| Done | **Clang RTSan & `[[clang::nonblocking]]` Gate** | `cpp/core/`, `CMakeLists.txt` | **Clang RTSan** (`-fsanitize=realtime`, `[[clang::nonblocking]]`) | Added `DSPLAB_NONBLOCKING` annotations on real-time C++ render paths (`PolySynth::process`, oscillators, filters, saturator, WDF, Karplus-Strong), verified clean under `-Wfunction-effects`, and added optional `DSP_LAB_ENABLE_RTSAN` CMake gate. |
| Done | **Optional CLAP Plugin Export** | `cpp/plugin/CMakeLists.txt` | **`clap-juce-extensions`**, **Surge XT** | Added `DSP_LAB_ENABLE_CLAP` CMake option fetching `clap-juce-extensions` and wiring `clap_juce_extensions_plugin` alongside AU/VST3/Standalone builds. |
| Done | **Wait-Free `SpscRingBuffer` & `TripleBuffer`** | `rust/dsp-core/` | **`rtrb`**, **`triple_buffer`** | Implemented zero-dependency wait-free cache-line-padded `SpscRingBuffer<T, N>` (ordered audio/telemetry streams) and `TripleBuffer<T>` (latest-value parameter/snapshot handoff), verified with multithreaded and `rt_no_alloc` tests. |
| Done | **Python Typed Properties, `ProcessorChain` & `StreamingWavWriter`** | `adapters/python/` | **Spotify `pedalboard`** | Added typed property getters/setters on `PolySynthEngine`, composable `ProcessorChain` (`GainStage`, `SoftClipStage`, `MidSideWidthStage`), and O(1)-memory `StreamingWavWriter` for chunked 16-bit PCM WAV export while keeping zero-dependency `ctypes` C-ABI parity. |
| Done | **Browser `SharedArrayBuffer` Lock-Free Scopes** | `adapters/typescript/web-demo/` | **Casey Primozic's `web-synth`** (SAB + `Atomics`), **WAM 2.0** | Added `COOP`/`COEP`/`CORP` isolation headers in `serve.mjs`, zero-allocation `Atomics.store` ring-buffer telemetry in `worklet.js`, and `Atomics.load` live oscilloscope rendering in `index.html` with automatic `AnalyserNode` fallback + Unison controls. |

---

## Wave 3 — Completed (Oversampling, WDF Analog Modeling, Physical Modeling, Composable Graph & MPE Expression)

| Status | Item | Scope & Target | Inspiring OSS Projects | Delivered |
| :---: | --- | --- | --- | --- |
| Done | **Generalized `Oversampler<N>` & WDF Diode Clipper** | `cpp/core/`, `rust/dsp-core/` | **ChowDSP** (`chowdsp_wdf`, `chowdsp_utils`), **Odin 2** | Reusable C++ `Oversampler<N>` (`2x`/`4x` linear upsampling + anti-aliasing `TptSvf` + decimation) and cross-language `WdfDiodeClipper` (Wave Digital Filter passive RC + antiparallel diode clipper using wave scattering, `DSPLAB_NONBLOCKING` / `rt_no_alloc` verified). |
| Done | **Karplus-Strong Physical Modeling** | `cpp/core/`, `rust/dsp-core/` | **DaisySP** (caller-owned buffers), **Odin 2** | Cross-language `KarplusStrongString` plucked-string waveguide using pre-allocated `FractionalDelayLine`, deterministic noise-burst excitation (`pluck(freqHz, velocity)`), and one-pole damping feedback with zero allocations after `prepare`. |
| Done | **Composable `DspNode` / `Series` / `FxChain` Graph** | `rust/dsp-core/src/graph.rs` | **`fundsp`** (`AudioNode`/`AudioUnit`), **`knyst`**, **Elementary Audio** | Zero-dependency `DspNode` trait (`prepare`, `reset`, `process_block`) implemented for `TptSvf`, `LadderFilter`, `WdfDiodeClipper`, and `StftProcessor`, with zero-cost static `Series<A, B>` combinator (`rt_no_alloc` verified) and dynamic runtime-reorderable `FxChain`. |
| Done | **MPE Per-Note Expression (C++ / Rust / Python / WebMIDI + X/Y Pad)** | `cpp/core/`, `rust/`, `adapters/python/`, `adapters/typescript/` | **Surge XT** (`sst-voicemanager`), **`clap-juce-extensions`** | Added per-voice `pitchBendSemis`, `timbre` (`-1..1` → ±2 octaves cutoff offset), and `pressure` (`0..1` → resonance/gain boost) via `setNoteExpression` / `dsplab_synth_set_note_expression` across C++, Rust, FFI, WASM, Python (`set_note_expression`), WebMIDI (`0xE0` pitch bend + `0xD0`/`0xA0` aftertouch), and an interactive browser **X/Y Expressive Pad**. |

---

## Remaining Future Explorations

These optional extensions remain open for future investigation without adding dependencies to the core libraries:

| Item | Scope & Target | Inspiring OSS Projects | Goal |
| --- | --- | --- | --- |
| **Rust CLAP / VST3 Plugin (`nih-plug`)** | `rust/dsp-plugin/` | **`nih-plug`** (`nih_plug_egui` / `nih_plug_vizia`, `cargo-nih-plug`) | Add a native Rust plugin crate alongside JUCE 8 to benchmark C++20/JUCE vs. Rust/`nih-plug` on binary size, DAW CPU load, UI frame timing, and CLAP polyphonic modulation ergonomics. |
| **Cross-Platform Rust Standalone RT Engine (`cpal`)** | `rust/dsp-rt/` | **`cpal`**, **`nih_plug_standalone`** | Cross-platform standalone audio host (CoreAudio, WASAPI, ALSA, JACK) pairing `dsp-core`'s `SpscRingBuffer` and `TripleBuffer` as a portable counterpart to macOS-only `cpp/engine/dsp_rt_engine`. |
| **Large-Window Spectral Backend (`realfft`)** | `rust/dsp-core/` | **`realfft`** (`process_with_scratch`) | Optional Cargo feature behind `StftProcessor` using pre-allocated real-to-complex FFTs (`N/2 + 1` bins, zero allocations) for 1024/2048-pt windows while retaining the zero-dep radix-2 fallback for exact C++ bit-parity. |
| **Native `PyO3` / `maturin` Python Wheels** | `adapters/python/` | **`PyO3`**, **`rust-numpy`**, **Spotify `pedalboard`** | Optional native extension releasing the GIL (`py.allow_threads`) for zero-overhead NumPy array processing alongside the existing zero-dependency `ctypes` C-ABI parity adapter. |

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
    "spectral_mix": 0.0,
    "unison_voices": 1,
    "unison_detune_cents": 12.0
  }
}
```

- `waveform`: `0` = Sine, `1` = Saw, `2` = Square
- `filter_type`: `0` = TPT SVF 12dB, `1` = ZDF Ladder 24dB
- `spectral_mode`: `0` = Off (zero latency), `1` = Spectral Gate, `2` = Spectral Freeze, `3` = Robotize
- `unison_voices`: `1..7` (default `1`), `unison_detune_cents`: `0.0..50.0` (default `12.0`)
