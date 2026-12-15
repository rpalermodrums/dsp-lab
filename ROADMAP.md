# dsp-lab Roadmap

This roadmap organizes open-source DSP architecture patterns researched across C++20 synthesizers, Rust audio crates, Python audio/ML tooling, and WebAudio/WASM ecosystems into seven completed waves (Waves 1–7) spanning core instrument/FX completeness ("inside the box") and deterministic integration with the 4-layer Pocket ecosystem ("outside the box").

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

## Wave 4 — Completed (Core Instrument Lifecycle, 2-in/2-out Stereo FX, 8x8 FDN Reverb, Sample-Zone Engine & Cross-Platform RT Host)

Completes standalone synthesis lifecycle, frame-accurate sample-zone playback, 2-in/2-out stereo effects, and side-by-side C++20 CoreAudio vs. Rust `cpal` real-time host execution ("inside the box" completeness).

| Status | Item | Scope & Target | Inspiring OSS Projects | Delivered |
| :---: | --- | --- | --- | --- |
| Done | **Anti-Click Voice Stealing & Full MIDI Lifecycle (`CC64` Sustain, Retrigger, Panic/Seek)** | `cpp/core/`, `rust/dsp-core/`, C-ABI / FFI / WASM / Python | **Surge XT** (`sst-voicemanager`), **Dexed**, **Odin 2**, **`clap-juce-extensions`** | Upgraded `PolySynth` across C++20 and Rust with a pre-allocated ~3 ms fast-kill crossfade ramp per voice slot on voice steal and active retriggering (preserving bit-identical output when idle voices are available), `CC64` sustain-pedal state machine (`setSustainPedal` / `set_sustain_pedal` / `dsplab_synth_set_sustain`), and deterministic `panic()` (immediate zero of voices, filters, delays, and ramps) vs. `seekFlush()` / `seek_flush()` (~3 ms global fade-out + tail clear) across C++, Rust, Python (`PolySynthEngine`), and WASM/Browser (`CC64` + Shift Sustain Hold), verified under `rt_no_alloc` and `-Wfunction-effects`. |
| Done | **True Audio-In / Audio-Out Stereo FX Processor & 8x8 FDN Reverb** | `cpp/core/`, `cpp/cli/`, `rust/dsp-core/`, C-ABI / FFI / WASM / Python | **ChowDSP**, **Surge XT** (`sst-effects`), **Signalsmith Audio** (FDN), **Airwindows** | Delivered 2-in/2-out `DspEffectProcessor` (`StereoChorus -> StereoPhaser -> LookaheadCompressorLimiter -> FdnReverb8`) across C++20, Rust (`DspNode` + `rt_no_alloc`), C-ABI (`dsplab_fx_*`), Python (`StereoFxEngine`), non-overwriting C++ WAV CLI (`dsp_fx_cli`), and WASM/Browser post-FX controls—featuring an **8x8 Householder Feedback Delay Network (`FdnReverb8`)** with 8 mutually prime delay lines, one-pole HF damping, pre-delay, and stereo spread, quadrature `StereoChorus`, 4-stage allpass `StereoPhaser`, and feed-forward `LookaheadCompressorLimiter` with optional external sidechain and exact `latency_samples` / `tail_samples` reporting. |
| Done | **Frame-Accurate Sample-Zone Playback Engine** | `cpp/core/`, `rust/dsp-core/`, `rust/dsp-ffi/`, `adapters/python/` | **`sfizz`**, **Shortcircuit XT**, **Surge XT** | Implemented `SampleZoneEngine` across C++20, Rust (`rt_no_alloc` verified), C-ABI (`dsplab_sampler_*`), and Python (`SampleZonePlayer`) managing up to 16 zones and 16 voices over exact half-open `[start_frame, end_frame)` bounds with `OneShot`/`Gate` modes, 4-point Hermite pitch-ratio interpolation, ~3 ms anti-click fast-kill **choke groups**, **explicit `velocity_sensitivity`** (`0.0` = fixed unity receiver gain matching Pocket's `playable_export` pad-kit contract), and **declared micro-fades** (`fade_in_frames`, `fade_out_frames`, defaulting to `0` with zero implicit fades). |
| Done | **Cross-Platform `cpal` RT Engine (`rust/dsp-rt/`) & Native Host Matrix** | `rust/dsp-rt/`, `cpp/engine/`, `cpp/plugin/` | **`cpal`**, **`nih-plug`**, **`rtrb`** | Implemented cross-platform standalone Rust real-time host `rust/dsp-rt/` (`cpal` + `dsp-core` wait-free `SpscRingBuffer` command queue + atomic callback timing `callbacks`, `last_us`, `max_us`, `xruns`, and `--self-test` mode) paired with macOS CoreAudio `cpp/engine/dsp_rt_engine` (`--self-test`) and JUCE 8 AU/VST3/optional CLAP plugins. (A dedicated standalone `rust/dsp-plugin/` `nih-plug` GUI/CLAP/VST3 crate remains optional standalone future work.) |

---

## Wave 5 — Completed (Sealed Pocket Offline DSP & AURAL Measurement Kernels + `dsp_adapters` Bridge)

Replaces external CLI binary variance with sealed, zero-dependency offline transformation and Layer 1 AURAL `measurement` kernels across C++20, Rust, C-ABI FFI, CLI (`dsp_pocket_cli`), and Pocket-contract-compliant Python adapters (`E1`/`E2` offline signal & measurement integrity foundation).

| Status | Item | Scope & Target | Inspiring OSS Projects | Delivered |
| :---: | --- | --- | --- | --- |
| Done | **Native Zero-FFmpeg Resampling & Phase-Vocoder Warping (`dsplab_sinc/v1`, `dsplab_pvoc_transient/v1`)** | `cpp/core/`, `rust/dsp-core/`, `cpp/cli/` (`dsp_pocket_cli`), `rust/dsp-ffi/` | **`rubato`**, **`libsamplerate`**, **Signalsmith Stretch**, **Rubber Band**, **`realfft`** | Delivered two self-contained, zero-`ffmpeg` offline DSP kernels across C++20 and Rust with matching `extern "C"` ABI (`dsplab_sinc_*`, `dsplab_pvoc_*`) and C++ `dsp_pocket_cli` (`--self-test-json`, `--resample` refusing overwrite): (1) `KaiserSincResampler` (`dsplab_sinc/v1`), a Kaiser-windowed (`beta = 8.6`, 32-tap × 256-branch + linear sub-branch interpolation) polyphase sinc resampler with anti-aliasing downsample scaling, per-branch unity DC normalization, and linear-phase delay compensation; and (2) `TransientPhaseVocoder` (`dsplab_pvoc_transient/v1`), a 1024-pt Radix-2 FFT / 75% Hann COLA stereo time-stretcher with identity phase-locking around magnitude peaks and spectral-flux (`> 2.5x` running average) transient phase reset. |
| Done | **AURAL-Compatible Acoustic Measurement Kernel (`measurement` Evidence Only) & Zero-Phase Mid-Side Stem EQ** | `cpp/core/`, `rust/dsp-core/`, `rust/dsp-ffi/` | **`libebur128`** / **`ebur128`**, **ITU-R BS.1770-4**, **Essentia** | Delivered `dsplab_aural_measure_stereo` (`dsplab_aural_measure/v1`) and `dsplab_stem_eq_mid_side` (`dsplab_stem_eq/v1`) across C++20 and Rust over exact half-open `[start_frame, end_frame)` intervals: **ITU-R BS.1770-4 loudness** (two-stage high-shelf + RLB K-weighting with bilinear sample-rate retuning, 400 ms momentary, 3.0 s short-term, and `-70 LUFS` / `-10 LU` two-stage gated integrated LUFS), **4x polyphase FIR (12-tap/phase) inter-sample True-Peak (`dBTP`)** with exact `true_peak_frame`, **512-pt Hann STFT** (hop 256) power-weighted `spectral_centroid_hz` and half-wave-rectified `mean_spectral_flux`, and **zero-phase forward-backward SVF (`filtfilt`) Mid-Side stem isolator/EQ** (> 40 dB Mid-vs-Side isolation). |
| Done | **Pocket-Contract-Compliant Python DSP & AURAL Bridge (`pocket_adapters.py`)** | `adapters/python/dsplab_py/pocket_adapters.py`, `adapters/python/tests/test_dsp_quality.py` | **Pocket `dsp_adapters`**, **Spotify `pedalboard`**, **`PyO3`** / **`nanobind`** | Delivered zero-dependency `ctypes` C-ABI Python bindings targeting both `backend="rust"` and `backend="cpp"`: declarative `capabilities_list()` (`dsplab.capabilities/v1` exposing `dsplab_sinc/v1`, `dsplab_pvoc_transient/v1`, `dsplab_aural_measure/v1`, `dsplab_stem_eq/v1`, `dsplab_reference/v1` for Pocket `discover_dsp_adapters()`), integer-bar `quantized_pre_roll_beats` & Beat-1-anchored `build_preroll_warp_markers`, overwrite-refusing (`FileExistsError`) SHA-256-sealed `resample_wav`, `warp_wav_with_preroll`, and `extract_stem_mid_side_eq` (`human_listening: "not_performed"`), and strictly typed `measure_aural_buffers` / `measure_aural_wav` (`evidence_kind: "measurement"`), verified by 14-part cross-backend suite `(a)`–`(n)`. (Optional standalone PEP-517 `PyO3`/`nanobind` wheel packaging remains available as an isolated distribution wrapper.) |

---

## Wave 6 — Completed ("Glass-Box" Reference Synth & DAW Qualification Fixture: `dsplab_reference/v1` + Pocket Gates `E3`–`E7`)

Turns `dsp-lab`'s analytically known synthesis, sampling, MPE, and stereo FX engines into both a DAW-free high-craft reference renderer for Pocket musical proposals and an open-source "glass-box" qualification fixture replacing opaque commercial plugins across gates `E3`–`E7` (unblocking automated downstream project/promotion verification `E8`).

| Status | Item | Scope & Target | Inspiring OSS Projects | Delivered |
| :---: | --- | --- | --- | --- |
| Done | **Deterministic Multi-Timbral Reference Renderer (`dsplab_reference/v1`)** | `cpp/core/`, `rust/dsp-core/`, `rust/dsp-ffi/`, `adapters/python/` (`reference_renderer.py`), `presets/` | **DawDreamer**, **`sfizz`** (offline render bus), **Surge XT** headless CLI | Delivered opt-in multi-bus offline reference renderer (`midi_reference_render_wav`, `midi_reference_compare_wavs`, and zero-drift `fractions.Fraction` step-tempo `qn_to_frame`) across C++20 and Rust (`dsplab_synth_render_events`), combining 16-channel MPE `PolySynth` (`note_on_ch`, `note_off_ch`, `set_ch_expression`, `CC64` sustain, `SeekFlush`, sample-accurate `ParamSet` automation) with an optional `SampleZonePlayer` pad-kit bus (`[start_frame, end_frame)`, choke groups, `0.0` velocity sensitivity, zero implicit fades), `voicing_epiano.json` & `mpe_continuum_lead.json` reference presets, `capabilities_list()` `wave6_ready` probing, overwrite-refusing (`FileExistsError`) SHA-256-sealed WAV receipts (`dsplab.midi-reference-render/v1`, AURAL `measurement` sidecar, `human_listening: "not_performed"`), and frame-locked voicing comparison manifests (`dsplab.midi-reference-compare/v1`) for `pocket practice-review`. |
| Done | **Open-Source "Glass-Box" Qualification Fixture for Pocket Gates `E3`–`E7`** | `cpp/core/`, `rust/dsp-core/`, `rust/dsp-ffi/`, `adapters/python/tests/test_glassbox_gates.py` | **`pluginval`**, **`clap-validator`**, **Surge XT**, **ChowDSP** | Delivered 11 cross-language Wave 6 C-ABI qualification symbols (`rt_no_alloc` & `-Wfunction-effects` verified) and automated dual-backend qualification suite `test_glassbox_gates.py`: **`E3`** closed-form `[0, 1] <-> physical` transfer functions (`dsplab_param_norm_to_phys` / `dsplab_param_phys_to_norm`) and exact readback (`dsplab_synth_get_param`) across all 19 parameters `0..18` plus AURAL `spectral_centroid_hz` acoustic verification; **`E4`** sample-accurate sub-block automation curve rendering (`dsplab_synth_render_events`) with zero block-quantization jitter; **`E5`** MPE member-channel isolation (simultaneous identical MIDI note `60` on ch 2 `+12 st` & ch 3 `-12 st`), `CC64` sustain hold, and click-free loop-boundary `SeekFlush`; **`E6`** lossless 20-float `DspLabPresetSnapshot` (`dsplab_synth_export_snapshot` / `dsplab_synth_import_snapshot`) & relocatable `dsplab.preset/v1` JSON round-trip (including C++ -> Rust portability); and **`E7`** dynamic 2-in/2-out FX topology (`dsplab_fx_set_bypass_mask` / `dsplab_fx_get_bypass_mask`) with exact `72 -> 0` PDC `latency_samples` impulse alignment and `< -60 dBFS` 8x8 FDN reverb tail decay bounds. (Standalone `rust/dsp-plugin/` `nih-plug` wrapper remains optional future work.) |

---

## Wave 7 — Completed (Clasp-Compatible Loopback Gateway, Browser Voicing/Pad-Kit Workbench & Real-Time `Gate E9` Musical Transport)

Completes **"Outside the Box" 4-Layer Pocket Ecosystem Integration** across all seven roadmap waves without compromising the zero-dependency, allocation-free C++20 and Rust cores:

- **4-Layer Pocket Ecosystem Integration (Waves 5–7):** Bridges `dsp-lab`'s deterministic native and WASM kernels across all four layers of the Pocket architecture—**Layer 1 (AURAL)** objective signal measurement (Wave 5), **Layer 2 (Pocket Providers & `dsp_adapters`)** sealed offline DSP (Wave 5) and `dsplab_reference/v1` + `E3`–`E7` qualification gates (Wave 6), **Layer 3 (Clasp)** idempotent schema-versioned loopback gateway contracts (Wave 7), and **Layer 4 (Micro-Apps & RT Sandbox)** `COOP`/`COEP`-isolated WASM audition workbenches and `Gate E9` real-time musical transport (Wave 7).

All ecosystem-facing phases enforce Pocket's cross-boundary invariants alongside `dsp-lab`'s real-time and parity guarantees:
- **Byte-Hashed Media Identity & Immutability:** Every recording and render is identified strictly by its content bytes (`sha256`), never by filename or song title; offline kernels write exclusively to new paths and refuse any pre-existing `output_path`.
- **Separated Coordinate Clocks:** Source sample coordinates (half-open `[start_frame, end_frame)` at `sample_rate_hz`) and musical arrangement coordinates (rational `arrangement_qn` / integer `arrangement_milli_qn`, pulse, bar one, phrase start, and piecewise/step tempo maps) remain distinct types—never conflated through floating-point time drift.
- **Four Disjoint Evidence Kinds:** Objective acoustic `measurement` (AURAL), algorithmic `hypothesis` (model/heuristic interpretations), explicit `authored` control intent (`dsplab.preset/v1`, MIDI/MPE plans, warp markers, micro-fades), and attributed `listener` verdicts (`actor_kind: "human"`) are stored as separate records; conflicting hypotheses are preserved and never silently converted into edits or verdicts.
- **Zero Implicit Signal Mutation:** No hidden fades, gain normalization, sample-rate conversion, or crop expansion; every micro-fade, pre-roll, lookahead latency, or resampling kernel parameter is explicitly declared in input contracts and recorded in output receipts.

| Status | Item | Scope & Target | Inspiring OSS Projects | Delivered |
| :---: | --- | --- | --- | --- |
| Done | **Clasp-Compatible Loopback Gateway & WASM Audition Workbench (`dsplab_clasp_workbench/v1`)** | `adapters/python/dsplab_py/clasp_gateway.py`, `adapters/typescript/clasp-bench/index.html`, `adapters/python/tests/test_wave7_clasp_and_e9.py` | **WAM 2.0**, **Cmajor** Web Views, **Elementary Audio**, **Casey Primozic's `web-synth`** | Delivered Pocket Layer-3 `ClaspGateway` and loopback-only (`127.0.0.1`) HTTP workbench server (`start_clasp_workbench`) enforcing Host/Origin loopback validation (`403` on foreign `Origin`), `COOP`/`COEP` headers for browser `SharedArrayBuffer` scopes, and idempotent `request_id` journaling (`work_dir/requests/<request_id>.json` with replay vs. `idempotency_conflict` `dsplab.error/v1` refusal); deterministic bounded voicing proposal (`propose_voicings`: `no_addition` baseline + `shell_3_7_plus_bass`, `rootless_type_a_b`, `drop2_closed`, `quartal_modal` with geometric `total_semitone_motion`, `common_tones`, and `register_span_semis` and zero preference claims); non-overwriting `seal_render` (`dsplab_reference/v1` WAV + AURAL `measurement` sidecar); strict `submit_listening_report` gate refusing unsealed renders, non-human attribution, unconfirmed listening, or invalid `[start_frame, end_frame)` intervals before writing immutable `dsplab.clasp-listening-report/v1` receipts; and the Layer-4 **Clasp Voicing & Pad-Kit Audition Workbench** UI separating live `AudioWorklet` WASM preview (`Ephemeral Live WASM Preview — Not Listening Evidence`) from sealed offline WAV audition. |
| Done | **Sample-Accurate Dual-Clock Musical Transport & Post-v1 `Gate E9` Qualification (`dsplab_transport_e9/v1`)** | `cpp/core/`, `rust/dsp-core/`, `rust/dsp-ffi/`, `adapters/python/dsplab_py/transport.py`, `adapters/python/tests/test_wave7_clasp_and_e9.py` | **Ableton `Link`** (quantum/phase model), **`knyst`**, **`rtrb`**, **Clang RTSan** | Delivered allocation-free `MusicalTransport` across C++20 (`DSPLAB_NONBLOCKING` / `-Wfunction-effects`), Rust (`rt_no_alloc` 0-heap-allocation verified), 12-symbol `dsplab_transport_*` C-ABI FFI, `capabilities_list()` `wave7_ready` discovery, and Python `MusicalTransportEngine`: overflow-free integer rational dual clock (`hardware_frames` + exact `arrangement_milli_qn` with 0 drift over 1-hour / `172.8M`-frame runs), pre-allocated 32-note pattern slots on MPE channel `1` with sample-accurate mid-block bar-quantized pattern handoff (`stage_pattern(..., quantize_to_bar=True)`), live human MIDI takeover (`set_human_takeover(True)`) silencing channel-1 accompaniment while keeping channel-0 human notes uninterrupted, and fault-injected `Gate E9` callback XRUN/overload recovery (`notify_overload` preserving exact bar phase with click-free `seekFlush`) plus hard-zero `panic()`. |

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
    "unison_detune_cents": 12.0,
    "pitch_bend_range_semis": 48.0
  }
}
```

- `waveform`: `0` = Sine, `1` = Saw, `2` = Square
- `filter_type`: `0` = TPT SVF 12dB, `1` = ZDF Ladder 24dB
- `unison_voices`: `1..7` (optional, default `1`), `unison_detune_cents`: `0.0..50.0` (optional, default `12.0`), `pitch_bend_range_semis`: `1.0..48.0` (optional, default `48.0`) — all 19 `PolySynth` `ParamId` (`0..18`) fields round-trip losslessly via `DspLabPresetSnapshot` (Gate `E6`).
- `spectral_mode` (`0` = Off, `1` = Spectral Gate, `2` = Spectral Freeze, `3` = Robotize), `spectral_threshold`, `spectral_mix`: optional `StftProcessor` stage fields consumed by browser/standalone spectral-chain presets (`presets/glass_freeze.json`) and ignored when loading into `PolySynthEngine` alone.
