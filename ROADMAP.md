# dsp-lab Roadmap

This roadmap organizes open-source DSP architecture patterns researched across C++20 synthesizers, Rust audio crates, Python audio/ML tooling, and WebAudio/WASM ecosystems into three completed foundational waves (Waves 1–3) and four proposed next phases (Waves 4–7) spanning core instrument/FX completeness ("inside the box") and deterministic integration with the 4-layer Pocket ecosystem ("outside the box").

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

## Proposed Next Phases (Waves 4–7)

Waves 4–7 evolve `dsp-lab` along two complementary axes without compromising the zero-dependency, allocation-free C++20 and Rust cores:

1. **"Inside the Box" Core DSP Completeness (Wave 4):** Finishes `dsp-lab` as a production-grade polyphonic instrument, true 2-in/2-out stereo FX processor, frame-accurate sample-zone engine, and side-by-side C++20/JUCE 8 vs. Rust/`nih-plug` + CoreAudio/`cpal` real-time benchmark suite.
2. **"Outside the Box" 4-Layer Pocket Ecosystem Integration (Waves 5–7):** Bridges `dsp-lab`'s deterministic native and WASM kernels across all four layers of the Pocket architecture—**Layer 1 (AURAL)** objective signal measurement, **Layer 2 (Pocket Providers & `dsp_adapters`)** sealed offline DSP and `E1`–`E9` qualification gates, **Layer 3 (Clasp)** schema-versioned session/capability contracts, and **Layer 4 (Micro-Apps & RT Sandbox)** loopback browser audition workbenches and real-time practice accompaniment.

All ecosystem-facing phases enforce Pocket's cross-boundary invariants alongside `dsp-lab`'s real-time and parity guarantees:
- **Byte-Hashed Media Identity & Immutability:** Every recording and render is identified strictly by its content bytes (`sha256`), never by filename or song title; offline kernels write exclusively to new paths and refuse any pre-existing `output_path`.
- **Separated Coordinate Clocks:** Source sample coordinates (half-open `[start_frame, end_frame)` at `sample_rate_hz`) and musical arrangement coordinates (rational `arrangement_qn`, pulse, bar one, phrase start, and piecewise/step tempo maps) remain distinct types—never conflated through floating-point time drift.
- **Four Disjoint Evidence Kinds:** Objective acoustic `measurement` (AURAL), algorithmic `hypothesis` (model/heuristic interpretations), explicit `authored` control intent (`dsplab.preset/v1`, MIDI/MPE plans, warp markers, micro-fades), and attributed `listener` verdicts (`actor_kind: "human"`) are stored as separate records; conflicting hypotheses are preserved and never silently converted into edits or verdicts.
- **Zero Implicit Signal Mutation:** No hidden fades, gain normalization, sample-rate conversion, or crop expansion; every micro-fade, pre-roll, lookahead latency, or resampling kernel parameter is explicitly declared in input contracts and recorded in output receipts.

---

### Wave 4 — Core Instrument, Audio-In FX & Acoustic Space ("Inside the Box" Completeness)

Completes the standalone synthesis, sampling, stereo effects, and cross-language plugin/host matrix so `dsp-lab` covers full polyphonic instrument lifecycle, 2-in/2-out audio processing, and Rust vs. C++20 native host benchmarks.

| Status | Item | Scope & Target | Inspiring OSS Projects | Planned Deliverable & Contract |
| :---: | --- | --- | --- | --- |
| Planned | **Anti-Click Dual-Buffer Voice Manager & Full Lifecycle (`CC64` Sustain, Retrigger, Panic/Seek)** | `cpp/core/`, `rust/dsp-core/`, C-ABI / FFI / WASM / Python | **Surge XT** (`sst-voicemanager`), **Dexed**, **Odin 2**, **`clap-juce-extensions`** | Upgrade `PolySynth` voice allocation with a pre-allocated 2–5 ms fast-kill crossfade shadow buffer per voice slot so voice stealing and same-note retriggering eliminate step-discontinuity clicks (`< -90 dBFS` transient); add full `CC64` sustain-pedal state machine (`Active` → `Sustained` while pedal held → `Release` on pedal lift, preserving MPE per-note channel isolation), configurable global and MPE member pitch-bend ranges (`±2` / `±12` / `±24` / `±48` semitones), and deterministic `panic()` (immediate zero + filter/delay clear) vs. `seek_flush()` (bounded fast ramp + tail reset) hooks verified under `rt_no_alloc` and Clang RTSan. |
| Planned | **True Audio-In / Audio-Out Stereo FX Processor & 8x8 FDN Reverb** | `cpp/core/`, `cpp/plugin/`, `cpp/cli/`, `rust/dsp-core/`, `adapters/python/` | **ChowDSP**, **Surge XT** (`sst-effects`), **Signalsmith Audio** (FDN), **Airwindows** | Add a dedicated 2-in/2-out `DspEffectProcessor` target (AU `aufx` / VST3 FX / CLAP FX plugins + deterministic CLI & Python WAV-to-WAV processor) expanding `DspNode` / `FxChain` and C++ core with: (a) an **8x8 Hadamard/Householder Feedback Delay Network (FDN) reverb** with mutually prime modulated delay lines, high/low shelf damping, and pre-delay; (b) stereo **chorus and allpass phaser** modulation stages; and (c) a feed-forward stereo **compressor / brickwall lookahead limiter** with optional external sidechain bus and exact integer-sample `latency_samples` and `tail_samples` reporting. |
| Planned | **Frame-Accurate Sample-Zone Playback Engine** | `cpp/core/`, `rust/dsp-core/`, `rust/dsp-ffi/`, `rust/dsp-wasm/` | **`sfizz`**, **Shortcircuit XT**, **Surge XT** | Caller-owned-buffer sample-zone voice engine addressing immutable PCM buffers on exact half-open `[start_frame, end_frame)` intervals with `OneShot` and `Gate` trigger modes, mutually exclusive **choke groups** (routed through the 2–5 ms anti-click fast-kill crossfade), 4-point Hermite / polyphase pitch-ratio playback, **explicit velocity-to-gain policy** (supporting fixed-0% velocity sensitivity / unity receiver gain to match Pocket's `playable_export` pad-kit contract without double-scaling dynamics), and **declared micro-fades** (`fade_in_frames`, `fade_out_frames`, defaulting to `0` and never applied implicitly). |
| Planned | **Rust `nih-plug` CLAP/VST3 Plugin & `cpal` Cross-Platform RT Engine** | `rust/dsp-plugin/`, `rust/dsp-rt/`, `cpp/plugin/`, `cpp/engine/` | **`nih-plug`** (`nih_plug_egui` / `nih_plug_vizia`, `cargo-nih-plug`), **`cpal`** | Implement a native Rust CLAP/VST3 synth & FX plugin crate (`rust/dsp-plugin/`) and a cross-platform standalone RT host (`rust/dsp-rt/` across CoreAudio, WASAPI, ALSA, and JACK wired to `dsp-core`'s wait-free `SpscRingBuffer` and `TripleBuffer`), completing reproducible side-by-side benchmarks of **JUCE 8 vs. `nih-plug`** (binary footprint, DAW audio-thread CPU %, P99.9 block latency, CLAP polyphonic modulation ergonomics) and **macOS CoreAudio vs. `cpal`** callback jitter. |

---

### Wave 5 — Sealed Pocket Offline DSP & Measurement Kernels (AURAL + `dsp_adapters` Bridge)

Replaces external CLI binary variance with sealed, bit-reproducible offline transformation and Layer 1 AURAL `measurement` kernels exposed to Layer 2 Pocket workflows through a GIL-releasing Python wheel (`E1`/`E2` offline signal & measurement integrity foundation).

| Status | Item | Scope & Target | Inspiring OSS Projects | Planned Deliverable & Contract |
| :---: | --- | --- | --- | --- |
| Planned | **Native Zero-FFmpeg Resampling & Phase-Vocoder Warping (`dsplab_sinc/v1`, `dsplab_pvoc_transient/v1`)** | `cpp/core/`, `rust/dsp-core/` (optional `realfft` scratch feature + zero-dep reference), `cpp/cli/`, `rust/dsp-cli/` | **`rubato`**, **`libsamplerate`**, **Signalsmith Stretch**, **Rubber Band**, **`realfft`** (`process_with_scratch`) | Deliver two self-contained offline DSP kernels with zero `ffmpeg` subprocess dependency: (1) `dsplab_sinc/v1`, a 28-bit-accurate Kaiser-windowed polyphase sinc resampler with exact rational ratio stepping and linear-phase delay compensation; and (2) `dsplab_pvoc_transient/v1`, a phase-locked transient-preserving phase-vocoder / WSOLA hybrid warper (backed by pre-allocated 1024/2048/4096-pt real-to-complex FFT scratch buffers) supporting Pocket's integer-bar `quantized_pre_roll_beats` warm-up trimming and dense piecewise `warp_markers` (`source_frame` ↔ `arrangement_qn`). Both refuse pre-existing `output_path` targets, apply zero implicit gain or fades, and emit cross-platform bit-reproducible receipts (`input_sha256`, `output_sha256`, `exact_output_frames`, `algorithmic_latency_frames`). |
| Planned | **AURAL-Compatible Acoustic Measurement Kernel (`measurement` Evidence Only)** | `cpp/core/`, `rust/dsp-core/`, `rust/dsp-ffi/` | **`libebur128`** / **`ebur128`**, **ITU-R BS.1770-4**, **Essentia**, **`realfft`** | Fast SIMD/native acoustic analyzer operating on exact `[start_frame, end_frame)` intervals and emitting strictly typed `measurement` evidence (never `hypothesis` labels or musical verdicts): **ITU-R BS.1770-4 loudness** (400 ms momentary, 3 s short-term, gated integrated LUFS, LRA) + **4x polyphase FIR inter-sample True-Peak (`dBTP`)** with exact peak `source_frame` locations; **multi-resolution STFT** (512/2048/8192-pt) spectral sub-band energy, centroid/flatness, and half-wave-rectified spectral flux; and **zero-phase forward-backward (`filtfilt` / linear-phase FIR) Mid-Side stem EQ** accelerating Pocket's `stem_extract_eq` path—all stamped with explicit coverage metadata (`analyzed_frame_range`, `sample_rate_hz`, `window_hop_frames`, `boundary_padding_policy`, `input_sha256`). |
| Planned | **Native `PyO3` / `nanobind` Wheel (`dsplab-python`)** | `adapters/python/`, `rust/dsp-py/` (`maturin`), `cpp/` (`nanobind` parity target) | **`PyO3`**, **`rust-numpy`**, **`nanobind`**, **Spotify `pedalboard`** | Isolated PEP-517 typed Python wheel (`dsplab-python`) providing zero-copy planar/interleaved `numpy.ndarray` bindings that release the Python GIL (`py.allow_threads` / `nb::gil_scoped_release`) across resampling, warping, AURAL measurement, Mid-Side stem EQ, and synthesis, exporting a declarative `capabilities_list` (`dsplab_sinc/v1`, `dsplab_pvoc_transient/v1`, `dsplab_aural_measure/v1`, `dsplab_stem_eq/v1`, `dsplab_reference/v1`) auto-discoverable by Pocket's `discover_dsp_adapters()` alongside the zero-dep `ctypes` C-ABI fallback. |

---

### Wave 6 — "Glass-Box" Reference Synth & DAW Qualification Fixture (Pocket `midi_reference_render` + Gates `E3`–`E7`)

Turns `dsp-lab`'s analytically known synthesis, sampling, MPE, and stereo FX engines into both a DAW-free high-craft reference renderer for Pocket musical proposals and an open-source "glass-box" hardware/DAW qualification fixture replacing opaque commercial plugins across gates `E3`–`E7` (unblocking automated downstream project/promotion verification `E8`).

| Status | Item | Scope & Target | Inspiring OSS Projects | Planned Deliverable & Contract |
| :---: | --- | --- | --- | --- |
| Planned | **Deterministic Multi-Timbral Reference Renderer (`dsplab_reference/v1`)** | `cpp/core/`, `rust/dsp-core/`, `adapters/python/` (`dsplab-python`), `presets/` | **DawDreamer**, **`sfizz`** (offline render bus), **Surge XT** headless CLI | Opt-in high-craft multi-bus offline renderer backing Pocket's `midi_reference_render`, `harmony_voicing_propose` (low-masking polyphonic audition patches), `midi_expression_plan` (15-member-channel MPE pitch-bend, `CC74` timbre, and channel-pressure allocation), and `playable_export` (16-pad sample-zone kits with choke groups and fixed-0% velocity gain)—mapping rational `arrangement_qn` events through explicit tempo maps to exact `source_frame` offsets and writing sealed, frame-aligned WAV renders (`output_sha256`, separated `body_frames` and `tail_frames`, zero hidden normalization/fades) ready for immediate `pocket practice-review` A/B listening without opening a DAW. |
| Planned | **Open-Source "Glass-Box" Qualification Fixture for Pocket Gates `E3`–`E7`** | `cpp/plugin/` (JUCE 8 AU/VST3/CLAP), `rust/dsp-plugin/` (`nih-plug` VST3/CLAP), `presets/` | **`pluginval`**, **`clap-validator`**, **Surge XT**, **ChowDSP** | Replace license-gated, black-box commercial synths (such as Serum) in DAW qualification suites with `DspLab Synth` and `DspLab FX` as deterministic "glass-box" fixtures with 100% documented mathematical laws: **`E3`** closed-form normalized-to-physical parameter transfer functions (`0..1` → exact Hz / Q / dB / seconds verifiable via AURAL `measurement`); **`E4`** sample-accurate host automation curve rendering without hidden smoothing jitter; **`E5`** MPE member-channel sustain (`CC64`), pitch-bend, transport seek, and loop-wrap `seek_flush()` invariants; **`E6`** lossless round-trip equivalence between DAW binary state chunks and relocatable machine-independent `dsplab.preset/v1` JSON + byte-hashed sample references; and **`E7`** verified 2-in/2-out stereo FX routing, PDC `latency_samples` alignment, and FDN tail decay bounds. |

---

### Wave 7 — Clasp-Ready Browser Micro-Apps & Real-Time "Practice Partner" Sandbox (Layer 3/4 + Post-v1 `E9`)

Connects `dsp-wasm` and `dsp-lab`'s lock-free real-time transport to Layer 3 Clasp contracts, Layer 4 loopback micro-apps, and post-v1 interactive practice accompaniment (`E9`) while preserving the boundary between ephemeral live preview and sealed offline evidence.

| Status | Item | Scope & Target | Inspiring OSS Projects | Planned Deliverable & Contract |
| :---: | --- | --- | --- | --- |
| Planned | **Clasp-Compatible WASM Audition Micro-Apps (Layer 3/4 Loopback Workbenches)** | `rust/dsp-wasm/`, `adapters/typescript/` (`AudioWorklet` + `SharedArrayBuffer`), micro-app UIs | **WAM 2.0**, **Cmajor** Web Views, **Elementary Audio**, **Casey Primozic's `web-synth`** | Embed `dsp-wasm` (`AudioWorklet` + zero-GC scratch + `SharedArrayBuffer` lock-free telemetry) into focused loopback micro-apps—such as an **Interactive Voicing & Progression Bench** (`harmony_voicing_propose` / MPE `midi_expression_plan`) and a **Sample-Zone Pad Kit Auditioner** (`playable_export` slices, choke groups, declared micro-fade preview)—communicating strictly through revision-checked Pocket/Clasp JSON contracts with zero inference or network requests in the live suggestion loop, and enforcing a **mandatory deterministic `dsplab_reference/v1` offline render seal** (`output_sha256` + `[start_frame, end_frame)` / `arrangement_qn` linkage) before recording any `listener` verdict (`actor_kind: "human"` in `pocket.practice-feedback/v2`). |
| Planned | **Sample-Accurate Musical Transport & Post-v1 "Band in a Box" Proving Ground (`E9`)** | `cpp/core/`, `cpp/engine/`, `rust/dsp-core/`, `rust/dsp-rt/` | **Ableton `Link`** (quantum/phase model), **`knyst`**, **`rtrb`**, **Clang RTSan** | Extend the native real-time engines with a dual-clock musical transport tracking rational `arrangement_qn` (`num/den`) over step/piecewise tempo maps alongside monotonic hardware `source_frame` counters (zero floating-point drift), bar- and phrase-quantized pattern handoff via lock-free `TripleBuffer` clip snapshots with sub-block split rendering, and a fault-injected **`E9` qualification harness** testing synthetic callback overload/xrun recovery, `panic()` tail flush, and live human MIDI takeover—statically and dynamically enforcing (`rt_no_alloc` + `[[clang::nonblocking]]` / RTSan) that **zero ML inference, disk I/O, locks, or network calls** ever touch the audio thread. |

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
