# dsp-lab

A polyglot Digital Signal Processing (DSP) learning lab and audio engine monorepo, built from scratch to explore **real-time vs. offline DSP**, **strict real-time safety**, and **C++20 vs. Rust vs. Python/TypeScript (WASM)** tradeoffs.

Both core engines (`cpp/core/` and `rust/dsp-core/`) are **zero-dependency**, **allocation-free on the audio thread**, and verified to **< 1e-7 sample-level parity** across native, C-ABI FFI, Python, and WebAssembly targets. See [`ROADMAP.md`](ROADMAP.md) for wave history and future explorations.

## Repository Layout

```text
cpp/core/            Pure C++20 DSP library (zero OS/UI/file dependencies + C ABI)
cpp/tests/           Automated C++ DSP verification suite (ctest)
cpp/cli/             Offline synth WAV renderer, non-overwriting FX/Pocket DSP CLIs (dsp_fx_cli, dsp_pocket_cli) & RT/offline compare lab
cpp/engine/          Standalone native macOS CoreAudio real-time engine (--self-test & interactive)
cpp/plugin/          AU / VST3 / optional CLAP / Standalone polyphonic synth plugin (JUCE 8)
rust/dsp-core/       Pure Rust DSP core + unit tests + zero-allocation RT test harness (rt_no_alloc)
rust/dsp-cli/        Rust 30s 8-voice throughput benchmark
rust/dsp-rt/         Cross-platform standalone real-time audio engine (cpal + SpscRingBuffer + --self-test)
rust/dsp-ffi/        Rust cdylib exposing the identical extern "C" ABI (synth, MPE/snapshots/event-render, stereo FX bypass, sample zones, musical transport E9, offline sinc/pvoc/AURAL/stem-EQ)
rust/dsp-wasm/       Rust WebAssembly module with zero-GC linear-memory scratch buffers + FDN reverb/chorus
adapters/python/     Zero-dependency Python FFI, multi-timbral reference renderer (dsplab_reference/v1), MusicalTransportEngine (Gate E9), Clasp loopback gateway, Pocket Gates E3-E7/E9 suites & offline DSP bridge
adapters/typescript/ TypeScript WASM wrapper, Node runner, browser AudioWorklet studio demo & Layer-4 Clasp Voicing/Pad-Kit Audition Workbench (clasp-bench/)
presets/             Canonical dsplab.preset/v1 JSON factory & voicing/MPE reference presets shared across all targets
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
- **Sealed Offline Resampling, Phase-Vocoder Warping & AURAL Measurement (`KaiserSincResampler`, `TransientPhaseVocoder`, `aural_measure`, `pocket_adapters`)**
  - **`dsplab_sinc/v1` (`KaiserSincResampler`, `resample_wav`):** Zero-`ffmpeg` Kaiser-windowed (`beta = 8.6`, 32-tap × 256-branch + linear sub-branch interpolation) polyphase sinc stereo resampler with anti-aliasing downsample cutoff scaling, per-branch unity DC gain, linear-phase delay compensation, overwrite refusal (`FileExistsError`), and SHA-256-sealed `dsplab.dsp-resample/v1` receipts (`human_listening: "not_performed"`).
  - **`dsplab_pvoc_transient/v1` (`TransientPhaseVocoder`, `warp_wav_with_preroll`):** Pitch-preserving 1024-pt Radix-2 FFT / 75% Hann COLA stereo time-stretcher with identity phase-locking around local magnitude peaks, spectral-flux (`> 2.5x` running average) transient phase reset, integer-bar `quantized_pre_roll_beats`, Beat-1-anchored `build_preroll_warp_markers`, and sealed `dsplab.dsp-preroll-warp/v1` receipts.
  - **`dsplab_aural_measure/v1` (`measure_aural_buffers`, `measure_aural_wav`):** Objective acoustic analyzer over half-open `[start_frame, end_frame)` intervals emitting strictly typed `evidence_kind: "measurement"` (`dsplab.aural-measurement/v1`)—**ITU-R BS.1770-4** two-stage K-weighted momentary (400 ms), short-term (3.0 s), and two-stage gated integrated loudness (`LUFS`), **4x polyphase FIR inter-sample True-Peak (`dBTP`)** with exact `true_peak_frame`, and **512-pt Hann STFT** power-weighted `spectral_centroid_hz` & half-wave-rectified `mean_spectral_flux`.
  - **`dsplab_stem_eq/v1` (`extract_stem_mid_side_eq`):** Non-overwriting zero-phase forward-backward SVF (`filtfilt`) Mid-Side stem isolator and highpass/lowpass EQ emitting `dsplab.stem-eq/v1` receipts (> 40 dB Mid-vs-Side isolation), plus declarative `capabilities_list()` (`dsplab.capabilities/v1`) for Pocket `discover_dsp_adapters()` auto-discovery and `dsp_pocket_cli` in C++.
- **Multi-Timbral Reference Renderer & "Glass-Box" Qualification Fixture (`dsplab_reference/v1`, Gates `E3`–`E7`, `reference_renderer.py`)**
  - **`dsplab_reference/v1` (`qn_to_frame`, `midi_reference_render_wav`, `midi_reference_compare_wavs`):** Exact `fractions.Fraction` step-tempo piecewise quarter-note-to-frame integration (zero floating-point accumulation drift), sample-accurate sub-block event scheduler (`dsplab_synth_render_events` dispatching `NoteOnCh`, `NoteOffCh`, `ChExpr`, `ParamSet`, `Sustain`, and `SeekFlush`), optional `SampleZonePlayer` pad-kit bus mixing, overwrite-refusing (`FileExistsError`) SHA-256-sealed WAV receipts (`dsplab.midi-reference-render/v1`, AURAL `measurement` sidecar, `human_listening: "not_performed"`), and frame-locked candidate voicing comparison (`dsplab.midi-reference-compare/v1`) for `pocket practice-review`.
  - **Pocket Gates `E3`–`E7` Glass-Box Qualification (`test_glassbox_gates.py`):** Dual-backend (`rust` and `cpp`) qualification across **`E3`** closed-form `[0, 1] <-> physical` parameter transfer functions (`dsplab_param_norm_to_phys` / `dsplab_param_phys_to_norm`), exact `dsplab_synth_get_param` readback for all 19 parameters `0..18`, and AURAL `spectral_centroid_hz` acoustic verification; **`E4`** sample-accurate parameter automation curves & sub-block `frame_offset` shift invariance; **`E5`** MPE member-channel isolation (`note_on_ch` / `note_off_ch` / `set_ch_expression` with simultaneous identical MIDI note `60` bent `+12 st` vs `-12 st`), `CC64` sustain hold, and click-free loop-boundary `SeekFlush`; **`E6`** lossless 20-float `DspLabPresetSnapshot` & relocatable `dsplab.preset/v1` JSON round-trip (including C++ -> Rust portability); and **`E7`** dynamic 2-in/2-out FX bypass topology (`dsplab_fx_set_bypass_mask`) with exact `72 -> 0` PDC `latency_samples` impulse alignment and `< -60 dBFS` FDN reverb tail bounds.
- **Dual-Clock Musical Transport (`Gate E9`) & Clasp Loopback Workbench (`dsplab_transport_e9/v1`, `dsplab_clasp_workbench/v1`)**
  - **`dsplab_transport_e9/v1` (`MusicalTransport`, `MusicalTransportEngine`, `test_wave7_clasp_and_e9.py`):** Allocation-free (`DSPLAB_NONBLOCKING` / `rt_no_alloc`) dual-clock musical transport across C++20, Rust, 12-symbol `dsplab_transport_*` C-ABI FFI, and Python—tracking monotonic `hardware_frames` alongside an exact integer rational `arrangement_milli_qn` clock (zero drift over multi-hour runs), sample-accurate mid-block bar-quantized accompaniment pattern handoff on MPE channel `1`, live human MIDI takeover (`set_human_takeover(True)`) keeping channel `0` uninterrupted, fault-injected XRUN/overload phase-preserving recovery (`notify_overload`), and hard-zero `panic()`.
  - **`dsplab_clasp_workbench/v1` (`ClaspGateway`, `start_clasp_workbench`, `adapters/typescript/clasp-bench/`):** Loopback-only (`127.0.0.1`) Layer-3 Clasp HTTP gateway and Layer-4 browser **Voicing & Pad-Kit Audition Workbench** enforcing Host/Origin validation (`403` on foreign `Origin`), `COOP`/`COEP` `SharedArrayBuffer` headers, idempotent `request_id` journaling (`work_dir/requests/<request_id>.json`), bounded chord-voicing candidate generation (`no_addition` + 4 geometric profiles with zero preference claims), and a mandatory `dsplab_reference/v1` offline WAV render seal before accepting attributed `actor_kind: "human"` listening reports (`dsplab.clasp-listening-report/v1`).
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
  - **Python (`adapters/python/`):** `PolySynthEngine` (typed properties, channel-scoped MPE `note_on_ch`/`note_off_ch`/`set_ch_expression`, `get_param`, `set_sustain`, `panic`, `seek_flush` + `backend="rust"|"cpp"`), `StereoFxEngine` (2-in/2-out FX + dynamic `bypass_mask` + `latency_samples`/`tail_samples`), `SampleZonePlayer` (`[start_frame, end_frame)` + choke groups + `velocity_sensitivity`), `MusicalTransportEngine` (`dsplab_transport_e9/v1` zero-drift dual-clock transport, human MIDI takeover & XRUN recovery), `ClaspGateway` / `start_clasp_workbench` (`dsplab_clasp_workbench/v1`), `dsplab_reference/v1` multi-timbral reference renderer (`qn_to_frame`, `midi_reference_render_wav`, `midi_reference_compare_wavs`), Pocket-contract offline adapters (`capabilities_list`, `resample_wav`, `warp_wav_with_preroll`, `measure_aural_buffers`, `measure_aural_wav`, `extract_stem_mid_side_eq`), offline `RenderEngine`, `ProcessorChain`, `StreamingWavWriter`, and `dsplab.preset/v1` loader.
  - **Browser Studio (`adapters/typescript/web-demo/`):** `AudioWorklet` WASM synth with `SharedArrayBuffer` lock-free oscilloscope (`Atomics` + `COOP`/`COEP` headers, automatic `AnalyserNode` fallback), **8x8 FDN Reverb & Stereo Chorus** controls, **Sustain Hold (`CC64` / Shift)** toggle + Panic, `AudioParam` descriptors, WebMIDI (Notes, CC 64/74/71, Pitch Bend, Aftertouch), interactive **X/Y Expressive Pad**, factory presets, and URL-hash patch sharing.
  - **Clasp Voicing & Pad-Kit Audition Workbench (`adapters/typescript/clasp-bench/`):** Layer-4 loopback UI paired with `dsplab_py.clasp_gateway` (`:8788`), separating live `AudioWorklet` WASM previews from sealed offline `dsplab_reference/v1` WAV renders and attributed `dsplab.clasp-listening-report/v1` verdicts.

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

# Run sealed Pocket offline DSP & BS.1770-4 AURAL self-test JSON receipt or Kaiser sinc WAV resampler (refuses existing output path)
./build/cpp/cli/dsp_pocket_cli --self-test-json
./build/cpp/cli/dsp_pocket_cli --resample input_44k.wav output_48k.wav 48000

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

### Python FFI Parity, DSP Quality, Pocket Gates `E3`–`E7`/`E9` & Clasp Loopback Workbench

```bash
# Ensure C++ and Rust shared libraries are built (works from offline `build` or `build-plugin`)
cmake --build build --target dsp_core_shared
(cd rust && cargo build --release -p dsp-ffi)

# Run C++ vs. Rust sample-parity check, 14-part DSP quality suite (a)-(n), Wave 6 Gates E3-E7, and Wave 7 Gate E9 + Clasp suite
python3 adapters/python/tests/test_adapter.py
python3 adapters/python/tests/test_dsp_quality.py
python3 adapters/python/tests/test_glassbox_gates.py
python3 adapters/python/tests/test_wave7_clasp_and_e9.py

# Launch the loopback-only (127.0.0.1) Clasp Voicing & Pad-Kit Audition Workbench (COOP/COEP SharedArrayBuffer + sealed offline renders)
PYTHONPATH=adapters/python python3 -m dsplab_py.clasp_gateway --port 8788
# Open http://127.0.0.1:8788 in a browser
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
