# Changelog

All notable changes to **DSP-Lab** are documented in this file.

## 0.7.0 — Waves 1–7 Complete

First tagged milestone release (`v0.7.0`) covering Waves 1 through 7 of **DSP-Lab**: twin zero-allocation C++20 and Rust real-time audio engines, offline precision DSP/measurement kernels, and deterministic glass-box qualification fixtures (`E3`–`E9`).

### Highlights

- **Twin Zero-Allocation C++20 & Rust Cores (`< 1e-7` Sample Parity):** Identical synthesis, modulation, filter, reverb, and sampler stages across C++20 (`SimdFloat4` NEON/SSE2, `[[clang::nonblocking]]` RealtimeSanitizer) and Rust (`CountingAlloc` zero-allocation harness, `DspNode`/`Series`/`FxChain`, wait-free `SpscRingBuffer` & `TripleBuffer`).
- **Expressive Engines, Stereo FX & Choke Sampler (Waves 1–4):** Channel-isolated MPE `PolySynth` (1–7 voice PolyBLEP unison, release-first voice stealing, `FixedModMatrix<8>`, 12 dB TPT SVF, 24 dB zero-delay-feedback Moog ladder, 2×/4× oversampled WDF diode clipper), `KarplusStrongString`, zero-allocation overlap-add `StftProcessor`, Chorus/Phaser/LookaheadLimiter + 8×8 Householder `FdnReverb8`, and 16-zone Hermite `SampleZoneEngine` with choke groups and anti-click sustain/panic/seek fades.
- **Offline Precision Kernels, AURAL Measurement & Dual-Clock Transport (Waves 5–7):** Zero-`ffmpeg` 28-bit Kaiser sinc resampler (`dsplab_sinc_28bit/v1`), transient-reset phase vocoder (`dsplab_pvoc_transient/v1`), ITU-R BS.1770-4 loudness + 4× True-Peak `dBTP` AURAL measurement kernel (`dsplab_aural_measure/v1`), zero-drift integer-rational dual-clock `MusicalTransport` (`hardware_frames` + `arrangement_milli_qn`, Gate `E9`), CoreAudio / Rust `cpal` / JUCE 8 AU+VST3+CLAP / `SharedArrayBuffer` `AudioWorklet` hosts, and Layer-4 Clasp Audition Workbench (`:8788`).
