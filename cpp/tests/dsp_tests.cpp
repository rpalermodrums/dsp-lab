#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

#include "dsplab/aural_measure.hpp"
#include "dsplab/c_api.h"
#include "dsplab/dynamics_fx.hpp"
#include "dsplab/fdn_reverb.hpp"
#include "dsplab/fx_processor.hpp"
#include "dsplab/karplus_strong.hpp"
#include "dsplab/ladder_filter.hpp"
#include "dsplab/mod_matrix.hpp"
#include "dsplab/modulation_fx.hpp"
#include "dsplab/musical_transport.hpp"
#include "dsplab/offline_ops.hpp"
#include "dsplab/oscillator.hpp"
#include "dsplab/oversampler.hpp"
#include "dsplab/param_map.hpp"
#include "dsplab/phase_vocoder.hpp"
#include "dsplab/poly_synth.hpp"
#include "dsplab/sample_zone_engine.hpp"
#include "dsplab/saturator.hpp"
#include "dsplab/simd.hpp"
#include "dsplab/sinc_resampler.hpp"
#include "dsplab/spsc_queue.hpp"
#include "dsplab/stft.hpp"
#include "dsplab/svf.hpp"
#include "dsplab/unison_osc.hpp"
#include "dsplab/wdf_clipper.hpp"

namespace {

int gFailures = 0;

void check(bool cond, const std::string& msg) {
  if (!cond) {
    std::cerr << "[FAIL] " << msg << "\n";
    ++gFailures;
  }
}

void testSvfUnitImpulse() {
  dsplab::TptSvf lp;
  lp.prepare(48000.0);
  lp.setMode(dsplab::SvfMode::Lowpass);
  lp.setParams(1000.0f, 0.7071f);

  // Sum of impulse response equals DC gain (should be ~1.0 for lowpass)
  double dcSum = 0.0;
  float lastSample = 0.0f;
  for (int i = 0; i < 4096; ++i) {
    const float y = lp.processSample(i == 0 ? 1.0f : 0.0f);
    check(std::isfinite(y), "SVF LP produced non-finite sample");
    dcSum += y;
    lastSample = y;
  }
  check(std::fabs(dcSum - 1.0) < 1e-3, "SVF LP DC gain should be ~1.0, got " + std::to_string(dcSum));
  check(std::fabs(lastSample) < 1e-6f, "SVF LP impulse tail should decay to ~0");

  dsplab::TptSvf hp;
  hp.prepare(48000.0);
  hp.setMode(dsplab::SvfMode::Highpass);
  hp.setParams(1000.0f, 0.7071f);
  double hpDcSum = 0.0;
  for (int i = 0; i < 4096; ++i) {
    hpDcSum += hp.processSample(i == 0 ? 1.0f : 0.0f);
  }
  check(std::fabs(hpDcSum) < 1e-3, "SVF HP DC gain should be ~0.0, got " + std::to_string(hpDcSum));
}

void testBlockSizeInvariance() {
  constexpr double kSr = 48000.0;
  constexpr size_t kTotal = 4096;

  auto renderWithChunks = [&](const std::vector<size_t>& chunkPattern) {
    dsplab::PolySynth synth;
    synth.prepare(kSr, 1024);
    synth.noteOn(60, 0.8f);
    synth.noteOn(64, 0.7f);
    synth.noteOn(67, 0.75f);

    std::vector<float> outL(kTotal, 0.0f);
    std::vector<float> outR(kTotal, 0.0f);
    size_t pos = 0;
    size_t idx = 0;
    while (pos < kTotal) {
      const size_t n = std::min(chunkPattern[idx % chunkPattern.size()], kTotal - pos);
      synth.process(outL.data() + pos, outR.data() + pos, n);
      pos += n;
      ++idx;
    }
    return std::pair{outL, outR};
  };

  auto [refL, refR] = renderWithChunks({1});
  auto [b64L, b64R] = renderWithChunks({64});
  auto [primeL, primeR] = renderWithChunks({13, 257, 7, 193});

  float maxDiff64 = 0.0f;
  float maxDiffPrime = 0.0f;
  for (size_t i = 0; i < kTotal; ++i) {
    maxDiff64 = std::max(maxDiff64, std::fabs(refL[i] - b64L[i]));
    maxDiff64 = std::max(maxDiff64, std::fabs(refR[i] - b64R[i]));
    maxDiffPrime = std::max(maxDiffPrime, std::fabs(refL[i] - primeL[i]));
    maxDiffPrime = std::max(maxDiffPrime, std::fabs(refR[i] - primeR[i]));
  }
  check(maxDiff64 < 1e-6f, "Block-size 64 invariance failed, maxDiff=" + std::to_string(maxDiff64));
  check(maxDiffPrime < 1e-6f, "Prime block-size invariance failed, maxDiff=" + std::to_string(maxDiffPrime));
}

void testPolyBlepBounds() {
  dsplab::PolyBlepOscillator osc;
  osc.prepare(48000.0);
  for (auto wf : {dsplab::Waveform::Sine, dsplab::Waveform::Saw, dsplab::Waveform::Square}) {
    osc.setWaveform(wf);
    for (double freq : {20.0, 440.0, 4000.0, 16000.0}) {
      osc.setFrequency(freq);
      osc.reset();
      for (int i = 0; i < 1024; ++i) {
        const float s = osc.next();
        check(std::isfinite(s) && std::fabs(s) <= 1.15f, "Oscillator out of bounds");
      }
    }
  }
}

void testPathologicalFuzz() {
  dsplab::PolySynth synth;
  synth.prepare(48000.0, 256);

  // Trigger 24 notes rapidly to exercise voice stealing on 8 voices
  for (int n = 36; n < 60; ++n) {
    synth.noteOn(n, 1.0f);
  }

  std::vector<float> outL(256), outR(256);
  dsplab::SynthParams p = synth.params();
  for (int block = 0; block < 40; ++block) {
    p.cutoffHz = (block % 2 == 0) ? 20.0f : 20000.0f;
    p.resonanceQ = (block % 3 == 0) ? 12.0f : 0.5f;
    p.delayFeedback = 0.92f;
    synth.setParams(p);
    synth.process(outL.data(), outR.data(), 256);
    for (size_t i = 0; i < 256; ++i) {
      check(std::isfinite(outL[i]) && std::isfinite(outR[i]), "Fuzz produced NaN/Inf");
      check(std::fabs(outL[i]) < 10.0f && std::fabs(outR[i]) < 10.0f, "Fuzz blew up amplitude");
    }
  }
}

void testCAbi() {
  dsplab_synth_t* s = dsplab_synth_create(48000.0, 128);
  check(s != nullptr, "C ABI synth creation failed");
  dsplab_synth_set_param(s, DSPLAB_PARAM_CUTOFF_HZ, 2400.0f);
  dsplab_synth_note_on(s, 60, 0.9f);

  float outL[128]{};
  float outR[128]{};
  dsplab_synth_process(s, outL, outR, 128);

  float energy = 0.0f;
  for (int i = 0; i < 128; ++i) {
    check(std::isfinite(outL[i]) && std::isfinite(outR[i]), "C ABI produced non-finite sample");
    energy += outL[i] * outL[i];
  }
  check(energy > 1e-6f, "C ABI synth produced silence after noteOn");
  dsplab_synth_destroy(s);
}

void testSpscQueue() {
  dsplab::SpscQueue<int, 8> q; // usable capacity = 7
  for (int i = 0; i < 7; ++i) {
    check(q.tryPush(i * 10), "SpscQueue push should succeed");
  }
  check(!q.tryPush(999), "SpscQueue should report full at capacity - 1");

  int val = -1;
  for (int i = 0; i < 7; ++i) {
    check(q.tryPop(val) && val == i * 10, "SpscQueue FIFO pop mismatch");
  }
  check(!q.tryPop(val), "SpscQueue should be empty");
}

void testOversampledSaturator() {
  dsplab::OversampledSaturator sat;
  sat.prepare(48000.0);
  for (int i = 0; i < 512; ++i) {
    const float x = std::sin(2.0f * 3.1415926f * 440.0f * static_cast<float>(i) / 48000.0f) * 2.0f;
    const float y = sat.processSample(x, 6.0f);
    check(std::isfinite(y) && std::fabs(y) <= 1.2f, "OversampledSaturator out of bounds");
  }
}

void testZeroPhaseFiltFilt() {
  constexpr size_t kN = 512;
  constexpr size_t kMid = kN / 2;
  std::vector<float> ir(kN, 0.0f);
  ir[kMid] = 1.0f;
  dsplab::zeroPhaseFiltFilt(ir, 48000.0, 1500.0f, 1.0f, dsplab::SvfMode::Lowpass);

  float maxSymErr = 0.0f;
  for (size_t k = 1; k < 100; ++k) {
    maxSymErr = std::max(maxSymErr, std::fabs(ir[kMid - k] - ir[kMid + k]));
  }
  check(maxSymErr < 1e-5f, "Zero-phase filtfilt impulse response not symmetric: " + std::to_string(maxSymErr));
}

void testStftColaAndFreeze() {
  dsplab::StftProcessor stft;
  stft.prepare(48000.0);
  stft.setMode(dsplab::SpectralMode::Bypass);

  constexpr size_t kN = 2048;
  std::vector<float> in(kN), out(kN);
  for (size_t i = 0; i < kN; ++i) {
    in[i] = std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f) * 0.7f;
    out[i] = stft.processSample(in[i]);
  }
  float maxErr = 0.0f;
  for (size_t i = dsplab::StftProcessor::kFftSize + dsplab::StftProcessor::kHopSize; i < kN; ++i) {
    maxErr = std::max(maxErr, std::fabs(out[i] - in[i - dsplab::StftProcessor::kFftSize]));
  }
  check(maxErr < 1e-4f, "STFT COLA reconstruction error too high: " + std::to_string(maxErr));

  stft.reset();
  stft.setMode(dsplab::SpectralMode::Freeze);
  stft.setMix(1.0f);
  for (size_t i = 0; i < 1024; ++i) {
    (void)stft.processSample(std::sin(2.0f * 3.14159265f * 330.0f * static_cast<float>(i) / 48000.0f));
  }
  float energy = 0.0f;
  for (size_t i = 0; i < 1024; ++i) {
    const float y = stft.processSample(0.0f);
    check(std::isfinite(y), "STFT Freeze produced non-finite sample");
    energy += y * y;
  }
  check(energy > 1.0f, "STFT Freeze should sustain energy on silence");
}

void testFixedModMatrix() {
  dsplab::FixedModMatrix<8> matrix;
  check(matrix.capacity() == 8, "FixedModMatrix<8> capacity should be 8");

  // Empty matrix evaluates to 0
  check(matrix.evaluateDest(dsplab::ModDest::Cutoff, 1.0f, -0.5f, 0.8f) == 0.0f,
        "Empty FixedModMatrix should evaluate to 0");

  // Bipolar accumulation across multiple sources to Cutoff
  matrix.setSlot(0, dsplab::ModSource::Env, dsplab::ModDest::Cutoff, 2.0f);
  matrix.setSlot(1, dsplab::ModSource::Lfo, dsplab::ModDest::Cutoff, -1.5f);
  matrix.setSlot(2, dsplab::ModSource::Velocity, dsplab::ModDest::Resonance, 0.5f);
  matrix.setSlot(3, dsplab::ModSource::Env, dsplab::ModDest::Drive, -0.25f);
  matrix.setSlot(4, dsplab::ModSource::Velocity, dsplab::ModDest::Gain, 0.8f);
  matrix.setSlot(5, dsplab::ModSource::Env, dsplab::ModDest::Cutoff, 10.0f, false); // disabled
  matrix.setSlot(99, dsplab::ModSource::Env, dsplab::ModDest::Cutoff, 100.0f);     // out-of-range ignored

  const float cutoffMod = matrix.evaluateDest(dsplab::ModDest::Cutoff, 0.5f, -0.4f, 0.9f);
  // 0.5 * 2.0 + (-0.4) * (-1.5) = 1.0 + 0.6 = 1.6
  check(std::fabs(cutoffMod - 1.6f) < 1e-6f,
        "FixedModMatrix Cutoff eval mismatch: got " + std::to_string(cutoffMod));

  const float resMod = matrix.evaluateDest(dsplab::ModDest::Resonance, 0.5f, -0.4f, 0.9f);
  check(std::fabs(resMod - 0.45f) < 1e-6f,
        "FixedModMatrix Resonance eval mismatch: got " + std::to_string(resMod));

  const float driveMod = matrix.evaluateDest(dsplab::ModDest::Drive, 0.5f, -0.4f, 0.9f);
  check(std::fabs(driveMod - (-0.125f)) < 1e-6f,
        "FixedModMatrix Drive eval mismatch: got " + std::to_string(driveMod));

  const float gainMod = matrix.evaluateDest(dsplab::ModDest::Gain, 0.5f, -0.4f, 0.9f);
  check(std::fabs(gainMod - 0.72f) < 1e-6f,
        "FixedModMatrix Gain eval mismatch: got " + std::to_string(gainMod));

  matrix.clear();
  check(matrix.evaluateDest(dsplab::ModDest::Cutoff, 1.0f, 1.0f, 1.0f) == 0.0f,
        "FixedModMatrix after clear() should evaluate to 0");
  check(matrix.evaluateDest(dsplab::ModDest::Gain, 1.0f, 1.0f, 1.0f) == 0.0f,
        "FixedModMatrix Gain after clear() should evaluate to 0");
}

void testLadderFilter() {
  // 1. DC gain at zero resonance (~1.0)
  dsplab::LadderFilter ladder;
  ladder.prepare(48000.0);
  ladder.setParams(1000.0f, 0.0f);

  float dcOut = 0.0f;
  for (int i = 0; i < 4096; ++i) {
    dcOut = ladder.processSample(0.25f);
    check(std::isfinite(dcOut), "LadderFilter DC produced non-finite sample");
  }
  const float dcGain = dcOut / 0.25f;
  check(std::fabs(dcGain - 1.0f) < 1e-3f,
        "LadderFilter DC gain should be ~1.0, got " + std::to_string(dcGain));

  // Small-signal impulse response sum should also be ~1.0 and decay to 0
  ladder.reset();
  double irSum = 0.0;
  float lastIr = 0.0f;
  for (int i = 0; i < 4096; ++i) {
    const float y = ladder.processSample(i == 0 ? 1e-3f : 0.0f);
    check(std::isfinite(y), "LadderFilter impulse produced non-finite sample");
    irSum += static_cast<double>(y) / 1e-3;
    lastIr = y;
  }
  check(std::fabs(irSum - 1.0) < 2e-3,
        "LadderFilter small-signal impulse DC gain should be ~1.0, got " + std::to_string(irSum));
  check(std::fabs(lastIr) < 1e-6f, "LadderFilter impulse tail should decay to ~0");

  // 2. Bounded self-oscillation at max resonance (1.0)
  ladder.reset();
  ladder.setParams(800.0f, 1.0f);
  float peak = 0.0f;
  double tailEnergy = 0.0;
  constexpr int kTotal = 24000;
  for (int i = 0; i < kTotal; ++i) {
    const float y = ladder.processSample(i == 0 ? 1e-3f : 0.0f);
    check(std::isfinite(y), "LadderFilter self-oscillation produced NaN/Inf");
    peak = std::max(peak, std::fabs(y));
    if (i >= kTotal / 2) {
      tailEnergy += static_cast<double>(y) * static_cast<double>(y);
    }
  }
  const double tailRms = std::sqrt(tailEnergy / static_cast<double>(kTotal / 2));
  check(peak < 4.0f, "LadderFilter self-oscillation amplitude blew up: peak=" + std::to_string(peak));
  check(tailRms > 0.05, "LadderFilter should sustain self-oscillation at resonance=1.0, rms=" + std::to_string(tailRms));

  // 3. C ABI filter type selection (Ladder24dB)
  dsplab_synth_t* s = dsplab_synth_create(48000.0, 128);
  dsplab_synth_set_param(s, DSPLAB_PARAM_FILTER_TYPE, 1.0f);
  dsplab_synth_set_param(s, DSPLAB_PARAM_CUTOFF_HZ, 1200.0f);
  dsplab_synth_set_param(s, DSPLAB_PARAM_RESONANCE_Q, 8.0f);
  dsplab_synth_note_on(s, 60, 0.9f);
  float outL[128]{};
  float outR[128]{};
  dsplab_synth_process(s, outL, outR, 128);
  float energy = 0.0f;
  for (int i = 0; i < 128; ++i) {
    check(std::isfinite(outL[i]) && std::isfinite(outR[i]), "C ABI Ladder24dB produced non-finite sample");
    energy += outL[i] * outL[i];
  }
  check(energy > 1e-6f, "C ABI Ladder24dB produced silence after noteOn");
  dsplab_synth_destroy(s);
}

void testReleaseStageVoiceStealing() {
  dsplab::PolySynth synth;
  synth.prepare(48000.0, 256);

  dsplab::SynthParams p = synth.params();
  p.attackSec = 0.005f;
  p.decaySec = 0.01f;
  p.sustainLevel = 0.8f;
  p.releaseSec = 0.5f;
  synth.setParams(p);

  auto hasNote = [&](int midiNote) {
    for (size_t i = 0; i < dsplab::PolySynth::kMaxVoices; ++i) {
      if (synth.voiceMidiNote(i) == midiNote) return true;
    }
    return false;
  };

  std::vector<float> outL(256), outR(256);
  auto advance = [&](size_t frames) {
    while (frames > 0) {
      const size_t n = std::min<size_t>(frames, 256);
      synth.process(outL.data(), outR.data(), n);
      frames -= n;
    }
  };

  // Fill all 8 voices with notes 60..67 (60 is oldest)
  for (int n = 60; n < 68; ++n) {
    synth.noteOn(n, 0.9f);
  }
  advance(1024); // reach sustain

  // Release note 65 first so its release level decays lower than note 67
  synth.noteOff(65);
  advance(4000);

  // Release note 67 later (still releasing, but higher level than note 65)
  synth.noteOff(67);
  advance(256);

  // Trigger note 72: must steal note 65 (releasing with lowest level), NOT 60 or 67
  synth.noteOn(72, 0.9f);
  check(!hasNote(65), "Voice stealing should steal lowest-level releasing note (65)");
  check(hasNote(60), "Voice stealing should preserve oldest held note (60) while releasing voices exist");
  check(hasNote(67), "Voice stealing should preserve higher-level releasing note (67)");
  check(hasNote(72), "New note (72) should be active");

  // Trigger note 73: must steal note 67 (remaining releasing voice), NOT 60
  synth.noteOn(73, 0.9f);
  check(!hasNote(67), "Voice stealing should steal remaining releasing note (67)");
  check(hasNote(60), "Voice stealing should still preserve oldest held note (60)");
  check(hasNote(73), "New note (73) should be active");

  // Trigger note 74: no releasing voices left, must fall back to oldest active note (60)
  synth.noteOn(74, 0.9f);
  check(!hasNote(60), "Voice stealing fallback should steal oldest active note (60)");
  check(hasNote(74), "New note (74) should be active");
}

void testSimdFloat4() {
  using dsplab::SimdFloat4;

  const SimdFloat4 s = SimdFloat4::splat(2.5f);
  alignas(16) float out[4]{};
  s.store(out);
  for (int i = 0; i < 4; ++i) {
    check(std::fabs(out[i] - 2.5f) < 1e-6f, "SimdFloat4::splat/store lane mismatch");
  }
  check(std::fabs(s.horizontalSum() - 10.0f) < 1e-6f,
        "SimdFloat4 splat horizontalSum mismatch: got " + std::to_string(s.horizontalSum()));

  alignas(16) const float arrA[4] = {1.0f, -2.0f, 3.5f, 4.0f};
  alignas(16) const float arrB[4] = {0.5f, 4.0f, -1.5f, 2.0f};
  alignas(16) const float arrC[4] = {1.0f, 1.0f, 1.0f, 1.0f};

  const SimdFloat4 a = SimdFloat4::load(arrA);
  const SimdFloat4 b = SimdFloat4::load(arrB);
  const SimdFloat4 c = SimdFloat4::load(arrC);

  (a + b).store(out);
  const float expectedAdd[4] = {1.5f, 2.0f, 2.0f, 6.0f};
  for (int i = 0; i < 4; ++i) {
    check(std::fabs(out[i] - expectedAdd[i]) < 1e-6f, "SimdFloat4 operator+ mismatch");
  }

  (a - b).store(out);
  const float expectedSub[4] = {0.5f, -6.0f, 5.0f, 2.0f};
  for (int i = 0; i < 4; ++i) {
    check(std::fabs(out[i] - expectedSub[i]) < 1e-6f, "SimdFloat4 operator- mismatch");
  }

  (a * b).store(out);
  const float expectedMul[4] = {0.5f, -8.0f, -5.25f, 8.0f};
  for (int i = 0; i < 4; ++i) {
    check(std::fabs(out[i] - expectedMul[i]) < 1e-6f, "SimdFloat4 operator* mismatch");
  }

  const SimdFloat4 fmaRes = SimdFloat4::fma(a, b, c);
  fmaRes.store(out);
  const float expectedFma[4] = {1.5f, -7.0f, -4.25f, 9.0f};
  for (int i = 0; i < 4; ++i) {
    check(std::fabs(out[i] - expectedFma[i]) < 1e-6f, "SimdFloat4 fma mismatch");
  }

  check(std::fabs(a.horizontalSum() - 6.5f) < 1e-6f,
        "SimdFloat4 a.horizontalSum mismatch: got " + std::to_string(a.horizontalSum()));
  check(std::fabs(fmaRes.horizontalSum() - (-0.75f)) < 1e-6f,
        "SimdFloat4 fma.horizontalSum mismatch: got " + std::to_string(fmaRes.horizontalSum()));
}

void testUnisonOscillator() {
  constexpr double kSr = 48000.0;

  // 1. 1-voice exact parity with standalone PolyBlepOscillator (L == R == osc.next())
  for (auto wf : {dsplab::Waveform::Sine, dsplab::Waveform::Saw, dsplab::Waveform::Square}) {
    dsplab::PolyBlepOscillator ref;
    ref.prepare(kSr);
    ref.setWaveform(wf);
    ref.setFrequency(440.0);
    ref.reset(0.0);

    dsplab::UnisonOscillator uni;
    uni.prepare(kSr);
    uni.setWaveform(wf);
    uni.setUnison(1, 18.0f);
    uni.setFrequency(440.0);
    uni.reset(0.0);

    float maxDiff = 0.0f;
    for (int i = 0; i < 1024; ++i) {
      const float r = ref.next();
      const auto s = uni.next();
      check(s.left == s.right, "UnisonOscillator 1-voice must be centered (L == R)");
      maxDiff = std::max(maxDiff, std::fabs(s.left - r));
    }
    check(maxDiff == 0.0f, "UnisonOscillator 1-voice parity mismatch: maxDiff=" + std::to_string(maxDiff));
  }

  // 2. 5-voice stereo spread & finite bounds
  dsplab::UnisonOscillator uni5;
  uni5.prepare(kSr);
  uni5.setWaveform(dsplab::Waveform::Saw);
  uni5.setUnison(5, 20.0f);
  uni5.setFrequency(220.0);
  uni5.reset(0.0);

  double energyL = 0.0;
  double energyR = 0.0;
  double diffEnergy = 0.0;
  for (int i = 0; i < 2048; ++i) {
    const auto s = uni5.next();
    check(std::isfinite(s.left) && std::isfinite(s.right), "UnisonOscillator 5-voice produced NaN/Inf");
    check(std::fabs(s.left) <= 3.0f && std::fabs(s.right) <= 3.0f,
          "UnisonOscillator 5-voice exceeded safe amplitude bounds");
    energyL += static_cast<double>(s.left) * static_cast<double>(s.left);
    energyR += static_cast<double>(s.right) * static_cast<double>(s.right);
    const double d = static_cast<double>(s.left) - static_cast<double>(s.right);
    diffEnergy += d * d;
  }
  check(energyL > 10.0 && energyR > 10.0, "UnisonOscillator 5-voice energy too low");
  check(diffEnergy > 1.0, "UnisonOscillator 5-voice failed to produce stereo spread");

  // 3. C ABI unison params produce true stereo width through PolySynth (even with delayMix=0)
  dsplab_synth_t* synth = dsplab_synth_create(kSr, 256);
  dsplab_synth_set_param(synth, DSPLAB_PARAM_DELAY_MIX, 0.0f);
  dsplab_synth_set_param(synth, DSPLAB_PARAM_UNISON_VOICES, 5.0f);
  dsplab_synth_set_param(synth, DSPLAB_PARAM_UNISON_DETUNE_CENTS, 20.0f);
  dsplab_synth_note_on(synth, 60, 0.9f);

  std::vector<float> outL(1024), outR(1024);
  dsplab_synth_process(synth, outL.data(), outR.data(), 1024);

  double synthDiffEnergy = 0.0;
  double synthEnergyL = 0.0;
  for (size_t i = 0; i < 1024; ++i) {
    check(std::isfinite(outL[i]) && std::isfinite(outR[i]), "C ABI Unison PolySynth produced non-finite sample");
    synthEnergyL += static_cast<double>(outL[i]) * static_cast<double>(outL[i]);
    const double d = static_cast<double>(outL[i]) - static_cast<double>(outR[i]);
    synthDiffEnergy += d * d;
  }
  check(synthEnergyL > 1e-4, "C ABI Unison PolySynth produced silence");
  check(synthDiffEnergy > 1e-4, "C ABI Unison PolySynth failed to preserve stereo width");
  dsplab_synth_destroy(synth);
}

void testOversampler4x() {
  constexpr double kSr = 48000.0;
  dsplab::Oversampler<4> os4;
  os4.prepare(kSr);
  check(os4.oversampledRate() == kSr * 4.0, "Oversampler<4> oversampledRate mismatch");

  // 1. Identity callable preserves DC (~1.0)
  float dcOut = 0.0f;
  for (int i = 0; i < 512; ++i) {
    dcOut = os4.processSample(1.0f, [](float s) noexcept DSPLAB_NONBLOCKING { return s; });
    check(std::isfinite(dcOut), "Oversampler<4> identity produced non-finite sample");
  }
  check(std::fabs(dcOut - 1.0f) < 1e-3f,
        "Oversampler<4> DC gain should be ~1.0, got " + std::to_string(dcOut));

  // 2. Nonlinear waveshaper stays finite and bounded
  os4.reset();
  double energy = 0.0;
  for (int i = 0; i < 1024; ++i) {
    const float x = std::sin(2.0f * 3.14159265f * 1000.0f * static_cast<float>(i) / static_cast<float>(kSr)) * 3.0f;
    const float y = os4.processSample(x, [](float s) noexcept DSPLAB_NONBLOCKING {
      return std::tanh(s * 2.5f);
    });
    check(std::isfinite(y) && std::fabs(y) <= 1.25f, "Oversampler<4> nonlinear output out of bounds");
    energy += static_cast<double>(y) * static_cast<double>(y);
  }
  check(energy > 50.0, "Oversampler<4> nonlinear output energy too low");
}

void testWdfDiodeClipper() {
  constexpr double kSr = 48000.0;
  dsplab::WdfDiodeClipper clipper;
  clipper.prepare(kSr);
  clipper.setCutoff(4000.0f);
  clipper.setDrive(1.0f);

  // 1. Small-signal DC passes nearly linearly (diode off)
  float smallDc = 0.0f;
  for (int i = 0; i < 1024; ++i) {
    smallDc = clipper.processSample(0.05f);
    check(std::isfinite(smallDc), "WdfDiodeClipper small-signal DC non-finite");
  }
  check(std::fabs(smallDc - 0.05f) < 2e-3f,
        "WdfDiodeClipper small-signal DC gain mismatch: got " + std::to_string(smallDc));

  // 2. High drive clips symmetrically and stays bounded even on extreme input
  clipper.reset();
  clipper.setDrive(12.0f);
  float posClip = 0.0f;
  for (int i = 0; i < 1024; ++i) {
    posClip = clipper.processSample(1.0f);
    check(std::isfinite(posClip), "WdfDiodeClipper positive clip non-finite");
  }
  clipper.reset();
  float negClip = 0.0f;
  for (int i = 0; i < 1024; ++i) {
    negClip = clipper.processSample(-1.0f);
    check(std::isfinite(negClip), "WdfDiodeClipper negative clip non-finite");
  }
  check(posClip > 0.3f && posClip < 1.2f,
        "WdfDiodeClipper should clip positive drive to diode knee (~0.5-0.9V), got " + std::to_string(posClip));
  check(std::fabs(posClip + negClip) < 1e-5f,
        "WdfDiodeClipper antiparallel diodes should be odd-symmetric");

  // 3. Cutoff attenuates high-frequency sine
  auto measureHfRms = [&](float cutoffHz) {
    clipper.reset();
    clipper.setDrive(1.0f);
    clipper.setCutoff(cutoffHz);
    double sumSq = 0.0;
    for (int i = 0; i < 1024; ++i) {
      const float x = 0.1f * std::sin(2.0f * 3.14159265f * 8000.0f * static_cast<float>(i) / static_cast<float>(kSr));
      const float y = clipper.processSample(x);
      check(std::isfinite(y), "WdfDiodeClipper HF sine non-finite");
      if (i >= 256) sumSq += static_cast<double>(y) * static_cast<double>(y);
    }
    return std::sqrt(sumSq / 768.0);
  };
  const double rmsLowCut = measureHfRms(1000.0f);
  const double rmsHighCut = measureHfRms(16000.0f);
  check(rmsLowCut < rmsHighCut * 0.5,
        "WdfDiodeClipper lower cutoff should attenuate 8 kHz tone");
}

void testKarplusStrongString() {
  constexpr double kSr = 48000.0;
  dsplab::KarplusStrongString ks;
  ks.prepare(kSr, 40.0f);
  ks.setDecay(0.992f);
  ks.setDamping(0.5f);
  ks.pluck(220.0f, 0.9f);

  constexpr int kTotal = 24000;
  double earlyEnergy = 0.0;
  double lateEnergy = 0.0;
  float peak = 0.0f;
  std::vector<float> firstRun(512);

  for (int i = 0; i < kTotal; ++i) {
    const float y = ks.processSample();
    check(std::isfinite(y), "KarplusStrongString produced NaN/Inf");
    peak = std::max(peak, std::fabs(y));
    if (i < 512) firstRun[static_cast<size_t>(i)] = y;
    if (i < 2048) {
      earlyEnergy += static_cast<double>(y) * static_cast<double>(y);
    } else if (i >= kTotal - 2048) {
      lateEnergy += static_cast<double>(y) * static_cast<double>(y);
    }
  }

  check(peak > 0.1f && peak <= 1.5f,
        "KarplusStrongString peak out of expected bounds: " + std::to_string(peak));
  check(earlyEnergy > 10.0,
        "KarplusStrongString plucked energy too low: " + std::to_string(earlyEnergy));
  check(lateEnergy < earlyEnergy * 0.25,
        "KarplusStrongString should decay over time");

  // Determinism check after reset() + pluck()
  ks.reset();
  ks.pluck(220.0f, 0.9f);
  float maxDiff = 0.0f;
  for (int i = 0; i < 512; ++i) {
    maxDiff = std::max(maxDiff, std::fabs(ks.processSample() - firstRun[static_cast<size_t>(i)]));
  }
  check(maxDiff == 0.0f, "KarplusStrongString pluck should be deterministic across reset");
}

void testMpeNoteExpression() {
  constexpr double kSr = 48000.0;
  constexpr size_t kFrames = 2048;

  auto renderNote = [&](bool callExpr, float bend, float timbre, float pressure, float baseCutoff = 1200.0f) {
    dsplab::PolySynth synth;
    synth.prepare(kSr, 256);
    dsplab::SynthParams p = synth.params();
    p.cutoffHz = baseCutoff;
    p.filterEnvAmount = 0.0f;
    p.lfoDepth = 0.0f;
    p.delayMix = 0.0f;
    synth.setParams(p);
    synth.noteOn(60, 0.8f);
    if (callExpr) {
      synth.setNoteExpression(60, bend, timbre, pressure);
    }
    std::vector<float> outL(kFrames), outR(kFrames);
    synth.process(outL.data(), outR.data(), kFrames);
    return outL;
  };

  // 1. All-zero expression preserves exact bit-for-bit parity
  const auto base = renderNote(false, 0.0f, 0.0f, 0.0f);
  const auto zeroExpr = renderNote(true, 0.0f, 0.0f, 0.0f);
  float zeroDiff = 0.0f;
  for (size_t i = 0; i < kFrames; ++i) {
    zeroDiff = std::max(zeroDiff, std::fabs(base[i] - zeroExpr[i]));
  }
  check(zeroDiff == 0.0f, "MPE zero expression should preserve exact parity, maxDiff=" + std::to_string(zeroDiff));

  // 2. Pitch bend changes waveform cleanly
  const auto bent = renderNote(true, 7.0f, 0.0f, 0.0f);
  double bendDiffSq = 0.0;
  for (size_t i = 0; i < kFrames; ++i) {
    check(std::isfinite(bent[i]) && std::fabs(bent[i]) < 4.0f, "MPE pitch bend output invalid");
    const double d = static_cast<double>(bent[i]) - static_cast<double>(base[i]);
    bendDiffSq += d * d;
  }
  check(bendDiffSq > 1.0, "MPE pitch bend failed to alter synth output");

  // 3. Timbre (+0.9 vs -0.9) shifts cutoff and measurably increases brightness (HF diff energy)
  const auto dark = renderNote(true, 0.0f, -0.9f, 0.0f, 600.0f);
  const auto bright = renderNote(true, 0.0f, 0.9f, 0.0f, 600.0f);
  double darkHfEnergy = 0.0;
  double brightHfEnergy = 0.0;
  for (size_t i = 1; i < kFrames; ++i) {
    check(std::isfinite(dark[i]) && std::isfinite(bright[i]), "MPE timbre output non-finite");
    const double dd = static_cast<double>(dark[i]) - static_cast<double>(dark[i - 1]);
    const double db = static_cast<double>(bright[i]) - static_cast<double>(bright[i - 1]);
    darkHfEnergy += dd * dd;
    brightHfEnergy += db * db;
  }
  check(brightHfEnergy > darkHfEnergy * 2.0,
        "MPE positive timbre should produce brighter output than negative timbre");

  // 4. Pressure boosts output level cleanly
  const auto pressed = renderNote(true, 0.0f, 0.0f, 0.8f);
  double baseEnergy = 0.0;
  double pressedEnergy = 0.0;
  for (size_t i = 0; i < kFrames; ++i) {
    check(std::isfinite(pressed[i]) && std::fabs(pressed[i]) < 4.0f, "MPE pressure output invalid");
    baseEnergy += static_cast<double>(base[i]) * static_cast<double>(base[i]);
    pressedEnergy += static_cast<double>(pressed[i]) * static_cast<double>(pressed[i]);
  }
  check(pressedEnergy > baseEnergy * 1.1, "MPE pressure should boost output energy");

  // 5. C ABI dsplab_synth_set_note_expression smoke test
  dsplab_synth_t* s = dsplab_synth_create(kSr, 256);
  dsplab_synth_set_param(s, DSPLAB_PARAM_DELAY_MIX, 0.0f);
  dsplab_synth_note_on(s, 60, 0.8f);
  dsplab_synth_set_note_expression(s, 60, 5.0f, 0.6f, 0.5f);
  std::vector<float> cL(512), cR(512);
  dsplab_synth_process(s, cL.data(), cR.data(), 512);
  double cEnergy = 0.0;
  for (size_t i = 0; i < 512; ++i) {
    check(std::isfinite(cL[i]) && std::isfinite(cR[i]), "C ABI MPE output non-finite");
    cEnergy += static_cast<double>(cL[i]) * static_cast<double>(cL[i]);
  }
  check(cEnergy > 1e-4, "C ABI MPE synth produced silence");
  dsplab_synth_destroy(s);
}

void testAntiClickStealSustainPanicSeekFlush() {
  constexpr double kSr = 48000.0;

  // 1. Anti-click 3 ms crossfade ramp on 8-voice steal & active note retrigger
  {
    dsplab::PolySynth synth;
    synth.prepare(kSr, 256);
    dsplab::SynthParams p = synth.params();
    p.waveform = dsplab::Waveform::Saw;
    p.cutoffHz = 6000.0f;
    p.drive = 1.0f;
    p.delayMix = 0.0f;
    p.attackSec = 0.002f;
    p.decaySec = 0.05f;
    p.sustainLevel = 1.0f;
    p.masterGain = 0.8f;
    synth.setParams(p);

    // Fill all 8 voices
    for (int n = 48; n < 56; ++n) {
      synth.noteOn(n, 1.0f);
    }
    std::vector<float> preL(512), preR(512);
    synth.process(preL.data(), preR.data(), 512);

    // Advance single frames until |lastSample| is substantial (> 0.15) to test worst-case steal point
    float prevL = preL.back();
    float prevR = preR.back();
    for (int step = 0; step < 128 && std::fabs(prevL) < 0.15f; ++step) {
      synth.process(&prevL, &prevR, 1);
    }
    check(std::fabs(prevL) >= 0.10f, "Expected substantial pre-steal amplitude, got " + std::to_string(prevL));

    // Steal all 8 active voices simultaneously; without a kill ramp, output would jump by ~|prevL|
    for (int n = 72; n < 80; ++n) {
      synth.noteOn(n, 1.0f);
    }
    std::vector<float> postL(256), postR(256);
    synth.process(postL.data(), postR.data(), 256);
    const float stealStepJump = std::fabs(postL[0] - prevL);
    check(stealStepJump < std::fabs(prevL) * 0.25f,
          "Anti-click voice steal step discontinuity too large: jump=" + std::to_string(stealStepJump) +
              " vs prev=" + std::to_string(prevL));
  }

  // 2. CC64 sustain pedal holds notes past noteOff until setSustainPedal(false), plus panic() & seekFlush()
  {
    dsplab_synth_t* s = dsplab_synth_create(kSr, 256);
    dsplab_synth_set_param(s, DSPLAB_PARAM_ATTACK_SEC, 0.005f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_DECAY_SEC, 0.02f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_SUSTAIN_LEVEL, 0.85f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_RELEASE_SEC, 0.04f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_DELAY_MIX, 0.35f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_DELAY_FEEDBACK, 0.65f);

    dsplab_synth_set_sustain(s, 1);
    dsplab_synth_note_on(s, 60, 0.9f);

    std::vector<float> bufL(4096), bufR(4096);
    dsplab_synth_process(s, bufL.data(), bufR.data(), 2048);

    // Key up while CC64 pedal is down -> note must remain sustained well beyond releaseSec (40 ms = 1920 frames)
    dsplab_synth_note_off(s, 60);
    for (int blk = 0; blk < 3; ++blk) {
      dsplab_synth_process(s, bufL.data(), bufR.data(), 4096);
    }
    double sustainedEnergy = 0.0;
    for (size_t i = 0; i < 4096; ++i) {
      sustainedEnergy += static_cast<double>(bufL[i]) * static_cast<double>(bufL[i]);
    }
    const double sustainedRms = std::sqrt(sustainedEnergy / 4096.0);
    check(sustainedRms > 0.03,
          "CC64 sustain pedal failed to hold note after noteOff: rms=" + std::to_string(sustainedRms));

    // Lift CC64 pedal -> note enters release and decays
    dsplab_synth_set_sustain(s, 0);
    dsplab_synth_set_param(s, DSPLAB_PARAM_DELAY_MIX, 0.0f);
    for (int blk = 0; blk < 2; ++blk) {
      dsplab_synth_process(s, bufL.data(), bufR.data(), 4096);
    }
    double releasedEnergy = 0.0;
    for (size_t i = 2048; i < 4096; ++i) {
      releasedEnergy += static_cast<double>(bufL[i]) * static_cast<double>(bufL[i]);
    }
    check(releasedEnergy < 1.0e-6,
          "Lifting CC64 sustain pedal should release sustained note to silence, energy=" +
              std::to_string(releasedEnergy));

    // Re-trigger with delay & sustain, then test seekFlush() (~3 ms smooth fade-out + cleared delay/sustain)
    dsplab_synth_set_param(s, DSPLAB_PARAM_DELAY_MIX, 0.45f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_DELAY_FEEDBACK, 0.80f);
    dsplab_synth_set_sustain(s, 1);
    dsplab_synth_note_on(s, 64, 0.95f);
    dsplab_synth_note_off(s, 64); // held by sustain
    dsplab_synth_process(s, bufL.data(), bufR.data(), 2048);

    float preFlushL = bufL[2047];
    float preFlushR = bufR[2047];
    for (int step = 0; step < 128 && std::fabs(preFlushL) < 0.08f; ++step) {
      dsplab_synth_process(s, &preFlushL, &preFlushR, 1);
    }
    dsplab_synth_seek_flush(s);
    std::vector<float> flushL(512), flushR(512);
    dsplab_synth_process(s, flushL.data(), flushR.data(), 512);
    check(std::fabs(flushL[0] - preFlushL) < 0.02f,
          "seekFlush() should start smooth 3 ms fade from last output without step click");
    float postFadeMax = 0.0f;
    for (size_t i = 200; i < 512; ++i) {
      postFadeMax = std::max({postFadeMax, std::fabs(flushL[i]), std::fabs(flushR[i])});
    }
    check(postFadeMax == 0.0f,
          "seekFlush() must reach exact zero after 3 ms fade with delays/sustain cleared, got " +
              std::to_string(postFadeMax));

    // Test panic() -> immediate exact zero on sample 0
    dsplab_synth_set_sustain(s, 1);
    dsplab_synth_note_on(s, 55, 1.0f);
    dsplab_synth_note_on(s, 62, 1.0f);
    dsplab_synth_process(s, bufL.data(), bufR.data(), 1024);
    dsplab_synth_panic(s);
    std::vector<float> panicL(256, 1.0f), panicR(256, 1.0f);
    dsplab_synth_process(s, panicL.data(), panicR.data(), 256);
    float panicPeak = 0.0f;
    for (size_t i = 0; i < 256; ++i) {
      panicPeak = std::max({panicPeak, std::fabs(panicL[i]), std::fabs(panicR[i])});
    }
    check(panicPeak == 0.0f, "panic() must immediately zero output, got peak=" + std::to_string(panicPeak));
    dsplab_synth_destroy(s);
  }
}

void testStereoFxSuiteAndCAbi() {
  constexpr double kSr = 48000.0;

  // 1. FdnReverb8: 8x8 Householder reverb tail energy, decay, and stereo spread
  {
    dsplab::FdnReverb8 rev;
    rev.prepare(kSr, 256);
    rev.setMix(1.0f);
    rev.setDecay(0.86f);
    rev.setDamping(0.35f);
    rev.setPreDelayMs(4.0f);
    rev.setStereoSpread(1.0f);
    check(rev.tailSamples() > 10000, "FdnReverb8 tailSamples() should reflect RT60 decay");

    // Feed 512-sample harmonic burst, then 36,000 samples of silence
    constexpr size_t kTotal = 36512;
    double earlyEnergy = 0.0;
    double lateEnergy = 0.0;
    double stereoDiffEnergy = 0.0;

    for (size_t i = 0; i < kTotal; ++i) {
      const float dry = (i < 512)
          ? (0.8f * std::sin(2.0f * 3.14159265f * 330.0f * static_cast<float>(i) / static_cast<float>(kSr)))
          : 0.0f;
      float yL = 0.0f;
      float yR = 0.0f;
      rev.processSample(dry, dry, yL, yR);
      check(std::isfinite(yL) && std::isfinite(yR), "FdnReverb8 produced non-finite sample");
      check(std::fabs(yL) < 2.0f && std::fabs(yR) < 2.0f, "FdnReverb8 exceeded safe amplitude bound");

      if (i >= 2500 && i < 8500) {
        earlyEnergy += 0.5 * (static_cast<double>(yL) * yL + static_cast<double>(yR) * yR);
        const double d = static_cast<double>(yL) - static_cast<double>(yR);
        stereoDiffEnergy += d * d;
      } else if (i >= 28000 && i < 34000) {
        lateEnergy += 0.5 * (static_cast<double>(yL) * yL + static_cast<double>(yR) * yR);
      }
    }
    check(earlyEnergy > 1.0e-2,
          "FdnReverb8 failed to sustain early tail energy after dry burst: " + std::to_string(earlyEnergy));
    check(lateEnergy > 0.0 && lateEnergy < earlyEnergy * 0.45,
          "FdnReverb8 tail should decay over time: early=" + std::to_string(earlyEnergy) +
              ", late=" + std::to_string(lateEnergy));
    check(stereoDiffEnergy > 1.0e-4,
          "FdnReverb8 should produce decorrelated stereo tail from mono input");
  }

  // 2. LookaheadCompressorLimiter: ~1.5 ms latency, strict brickwall ceiling, & external sidechain ducking
  {
    dsplab::LookaheadCompressorLimiter dyn;
    dyn.prepare(kSr, 256);
    check(dyn.latencySamples() == 72,
          "LookaheadCompressorLimiter expected 72-sample (1.5 ms @ 48 kHz) lookahead, got " +
              std::to_string(dyn.latencySamples()));
    check(dyn.tailSamples() >= dyn.latencySamples(), "Limiter tailSamples() < latencySamples()");

    dyn.setThresholdDb(-18.0f);
    dyn.setRatio(6.0f);
    dyn.setCeilingDb(-6.0f); // ~0.501187 linear ceiling
    const float ceilingLin = dyn.ceilingLinear();

    constexpr size_t kN = 4096;
    std::vector<float> inL(kN), inR(kN), outL(kN), outR(kN);
    for (size_t i = 0; i < kN; ++i) {
      // +12 dBFS hot sine + transient spike
      const float spike = (i == 400 || i == 1800) ? 6.0f : 0.0f;
      inL[i] = 3.5f * std::sin(2.0f * 3.14159265f * 220.0f * static_cast<float>(i) / static_cast<float>(kSr)) + spike;
      inR[i] = -3.2f * std::cos(2.0f * 3.14159265f * 220.0f * static_cast<float>(i) / static_cast<float>(kSr)) - spike;
    }
    dyn.process(inL.data(), inR.data(), outL.data(), outR.data(), kN);

    float maxAbs = 0.0f;
    double postLatencyEnergy = 0.0;
    for (size_t i = 0; i < kN; ++i) {
      check(std::isfinite(outL[i]) && std::isfinite(outR[i]), "LookaheadCompressorLimiter produced NaN/Inf");
      maxAbs = std::max({maxAbs, std::fabs(outL[i]), std::fabs(outR[i])});
      if (i >= dyn.latencySamples()) {
        postLatencyEnergy += static_cast<double>(outL[i]) * outL[i];
      }
    }
    check(maxAbs <= ceilingLin + 1.0e-6f,
          "Brickwall limiter exceeded -6 dBFS ceiling: maxAbs=" + std::to_string(maxAbs) +
              " vs ceiling=" + std::to_string(ceilingLin));
    check(postLatencyEnergy > 20.0, "LookaheadCompressorLimiter attenuated signal to near-silence");

    // External sidechain ducking test
    dyn.reset();
    dyn.setCeilingDb(0.0f);
    dyn.setThresholdDb(-24.0f);
    dyn.setRatio(10.0f);
    std::vector<float> probeIn(1024, 0.2f), zeroSc(1024, 0.0f), hotSc(1024, 2.0f);
    std::vector<float> unduckedL(1024), unduckedR(1024), duckedL(1024), duckedR(1024);
    dyn.process(probeIn.data(), probeIn.data(), unduckedL.data(), unduckedR.data(), 1024,
                zeroSc.data(), zeroSc.data());
    dyn.reset();
    dyn.process(probeIn.data(), probeIn.data(), duckedL.data(), duckedR.data(), 1024,
                hotSc.data(), hotSc.data());
    check(std::fabs(duckedL.back()) < std::fabs(unduckedL.back()) * 0.5f,
          "External sidechain failed to duck main stereo signal");
  }

  // 3. DspEffectProcessor C ABI end-to-end test (latency, ceiling, chorus/phaser/reverb tail)
  {
    dsplab_fx_t* fx = dsplab_fx_create(kSr, 256);
    check(fx != nullptr, "dsplab_fx_create returned nullptr");
    check(dsplab_fx_latency_samples(fx) > 0, "dsplab_fx_latency_samples should be > 0");
    check(dsplab_fx_tail_samples(fx) > dsplab_fx_latency_samples(fx),
          "dsplab_fx_tail_samples should exceed latency");

    dsplab_fx_set_param(fx, DSPLAB_FX_PARAM_CHORUS_MIX, 0.25f);
    dsplab_fx_set_param(fx, DSPLAB_FX_PARAM_PHASER_MIX, 0.20f);
    dsplab_fx_set_param(fx, DSPLAB_FX_PARAM_COMP_THRESH_DB, -12.0f);
    dsplab_fx_set_param(fx, DSPLAB_FX_PARAM_COMP_RATIO, 4.0f);
    dsplab_fx_set_param(fx, DSPLAB_FX_PARAM_LIMITER_CEILING_DB, -3.0f); // ~0.7079
    dsplab_fx_set_param(fx, DSPLAB_FX_PARAM_REVERB_MIX, 0.35f);
    dsplab_fx_set_param(fx, DSPLAB_FX_PARAM_REVERB_DECAY, 0.85f);
    dsplab_fx_set_param(fx, DSPLAB_FX_PARAM_REVERB_DAMPING, 0.30f);

    constexpr size_t kBurst = 2048;
    constexpr size_t kTail = 8192;
    std::vector<float> dryL(kBurst + kTail, 0.0f), dryR(kBurst + kTail, 0.0f);
    for (size_t i = 0; i < kBurst; ++i) {
      dryL[i] = 1.8f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / static_cast<float>(kSr));
      dryR[i] = 1.8f * std::sin(2.0f * 3.14159265f * 554.37f * static_cast<float>(i) / static_cast<float>(kSr));
    }

    std::vector<float> wetL(kBurst + kTail, 0.0f), wetR(kBurst + kTail, 0.0f);
    dsplab_fx_process(fx, dryL.data(), dryR.data(), wetL.data(), wetR.data(), kBurst + kTail);

    float fxPeak = 0.0f;
    double tailEnergy = 0.0;
    for (size_t i = 0; i < kBurst + kTail; ++i) {
      check(std::isfinite(wetL[i]) && std::isfinite(wetR[i]), "C ABI dsplab_fx_process produced NaN/Inf");
      fxPeak = std::max({fxPeak, std::fabs(wetL[i]), std::fabs(wetR[i])});
      if (i >= kBurst + 1024) {
        tailEnergy += 0.5 * (static_cast<double>(wetL[i]) * wetL[i] + static_cast<double>(wetR[i]) * wetR[i]);
      }
    }
    check(fxPeak <= 0.72f, "C ABI DspEffectProcessor exceeded limiter ceiling: peak=" + std::to_string(fxPeak));
    check(tailEnergy > 1.0e-3, "C ABI DspEffectProcessor should sustain 8x8 FDN tail after dry burst ends");

    dsplab_fx_reset(fx);
    dsplab_fx_destroy(fx);
  }
}

void testSampleZoneEngineAndCAbi() {
  constexpr double kSr = 48000.0;

  dsplab_sampler_t* sampler = dsplab_sampler_create(kSr, 256);
  check(sampler != nullptr, "dsplab_sampler_create returned nullptr");

  // 1. Exact [start_frame, end_frame) half-open slicing with sentinel guard frames outside window
  constexpr size_t kTotalSrc = 200;
  constexpr size_t kStart = 50;
  constexpr size_t kEnd = 87; // exact 37 frames: [50..86]
  constexpr size_t kExpectedLen = kEnd - kStart;

  std::vector<float> srcL(kTotalSrc, 999.0f);
  std::vector<float> srcR(kTotalSrc, -999.0f);
  for (size_t k = 0; k < kExpectedLen; ++k) {
    srcL[kStart + k] = 0.25f + 0.01f * static_cast<float>(k);
    srcR[kStart + k] = -0.20f - 0.01f * static_cast<float>(k);
  }

  const int32_t rc0 = dsplab_sampler_load_zone(
      sampler, 36, srcL.data(), srcR.data(), kTotalSrc, kStart, kEnd,
      /*one_shot=*/1, /*choke_group=*/0, /*velocity_sensitivity=*/0.0f,
      /*fade_in_frames=*/0, /*fade_out_frames=*/0);
  check(rc0 == 0, "dsplab_sampler_load_zone valid zone should return 0");

  // Mutate caller buffers after registration to prove engine owns a safe pre-allocated setup copy
  std::fill(srcL.begin(), srcL.end(), -12345.0f);
  std::fill(srcR.begin(), srcR.end(), 12345.0f);

  // Trigger at velocity = 0.2f and velocity = 1.0f to verify BOTH exact frame bounds AND
  // velocitySensitivity == 0.0f fixed unity receiver gain invariance!
  std::vector<float> vel02L(100, 1.0f), vel02R(100, 1.0f);
  dsplab_sampler_note_on(sampler, 36, 0.2f);
  dsplab_sampler_process(sampler, vel02L.data(), vel02R.data(), 100);

  std::vector<float> vel10L(100, 1.0f), vel10R(100, 1.0f);
  dsplab_sampler_note_on(sampler, 36, 1.0f);
  dsplab_sampler_process(sampler, vel10L.data(), vel10R.data(), 100);

  float windowMaxErr = 0.0f;
  float postWindowPeak = 0.0f;
  float velInvarianceDiff = 0.0f;
  for (size_t i = 0; i < 100; ++i) {
    velInvarianceDiff = std::max({velInvarianceDiff,
                                  std::fabs(vel02L[i] - vel10L[i]),
                                  std::fabs(vel02R[i] - vel10R[i])});
    if (i < kExpectedLen) {
      const float expL = 0.25f + 0.01f * static_cast<float>(i);
      const float expR = -0.20f - 0.01f * static_cast<float>(i);
      windowMaxErr = std::max({windowMaxErr, std::fabs(vel10L[i] - expL), std::fabs(vel10R[i] - expR)});
    } else {
      postWindowPeak = std::max({postWindowPeak, std::fabs(vel10L[i]), std::fabs(vel10R[i])});
    }
  }
  check(windowMaxErr == 0.0f,
        "SampleZoneEngine [start_frame, end_frame) samples diverged: maxErr=" + std::to_string(windowMaxErr));
  check(postWindowPeak == 0.0f,
        "SampleZoneEngine leaked samples past end_frame (half-open contract violated): peak=" +
            std::to_string(postWindowPeak));
  check(velInvarianceDiff == 0.0f,
        "velocitySensitivity == 0.0f must produce identical output across velocity 0.2 vs 1.0, diff=" +
            std::to_string(velInvarianceDiff));

  // 2. Choke-group silencing with 3 ms anti-click fast-kill ramp
  std::vector<float> openHat(4000, 0.75f);
  std::vector<float> closedHat(24, 0.20f);
  check(dsplab_sampler_load_zone(sampler, 42, openHat.data(), openHat.data(),
                                 openHat.size(), 0, openHat.size(), 1, /*choke_group=*/1, 0.0f, 0, 0) == 0,
        "Failed to load open hi-hat zone");
  check(dsplab_sampler_load_zone(sampler, 46, closedHat.data(), closedHat.data(),
                                 closedHat.size(), 0, closedHat.size(), 1, /*choke_group=*/1, 0.0f, 0, 0) == 0,
        "Failed to load closed hi-hat zone");

  dsplab_sampler_note_on(sampler, 42, 1.0f);
  std::vector<float> chokePreL(100), chokePreR(100);
  dsplab_sampler_process(sampler, chokePreL.data(), chokePreR.data(), 100);
  check(std::fabs(chokePreL.back() - 0.75f) < 1e-6f, "Open hat should be playing at 0.75 before choke");

  // Trigger closed hat in same choke group 1 -> must choke open hat via ~3 ms (144-frame) ramp
  dsplab_sampler_note_on(sampler, 46, 1.0f);
  std::vector<float> chokePostL(300), chokePostR(300);
  dsplab_sampler_process(sampler, chokePostL.data(), chokePostR.data(), 300);

  // Frame 0 includes closedHat (0.20) + openHat kill-ramp start (0.75) -> smooth continuation, not abrupt 0.20 drop
  check(chokePostL[0] > 0.85f,
        "Choke-group anti-click ramp failed to preserve open-hat amplitude on transition frame: got " +
            std::to_string(chokePostL[0]));

  // After 3 ms kill ramp (144 frames) and 24-frame closed hat, Pad 42's remaining 3,700 frames must be silent!
  float postChokeResidual = 0.0f;
  for (size_t i = 160; i < 300; ++i) {
    postChokeResidual = std::max({postChokeResidual, std::fabs(chokePostL[i]), std::fabs(chokePostR[i])});
  }
  check(postChokeResidual == 0.0f,
        "Choke group failed to silence choked voice after 3 ms kill ramp: residual=" +
            std::to_string(postChokeResidual));

  dsplab_sampler_destroy(sampler);

  // 3. Direct C++ SampleZoneEngine 4-point Hermite pitch-ratio (2.0x) & gated noteOff check
  dsplab::SampleZoneEngine cppSampler;
  cppSampler.prepare(kSr, 128);
  std::vector<float> sineZone(400);
  for (size_t i = 0; i < sineZone.size(); ++i) {
    sineZone[i] = std::sin(2.0f * 3.14159265f * static_cast<float>(i) / 40.0f);
  }
  check(cppSampler.loadZone(60, sineZone.data(), sineZone.data(), sineZone.size(),
                            0, sineZone.size(), /*oneShot=*/false, 0, /*velocitySensitivity=*/1.0f, 8, 8) == 0,
        "C++ SampleZoneEngine loadZone failed");
  cppSampler.noteOn(60, 0.5f, /*pitchRatio=*/1.5f);
  std::vector<float> pL(100), pR(100);
  cppSampler.process(pL.data(), pR.data(), 100);
  cppSampler.noteOff(60); // gated release -> 3 ms kill ramp
  std::vector<float> relL(200), relR(200);
  cppSampler.process(relL.data(), relR.data(), 200);
  check(std::fabs(relL[199]) == 0.0f, "Gated SampleZoneEngine voice should decay to 0 after noteOff + 3 ms");
}

void testKaiserSincResampler() {
  constexpr double kTwoPi = 6.28318530717958647692528676655900576;
  constexpr double kSr44 = 44100.0;
  constexpr double kSr48 = 48000.0;
  constexpr size_t kN44 = 44100; // 1.0 s

  std::vector<float> srcL(kN44), srcR(kN44);
  for (size_t i = 0; i < kN44; ++i) {
    srcL[i] = static_cast<float>(0.85 * std::sin(kTwoPi * 1000.0 * static_cast<double>(i) / kSr44));
    srcR[i] = static_cast<float>(0.85 * std::cos(kTwoPi * 1000.0 * static_cast<double>(i) / kSr44));
  }

  const size_t exp48 = dsplab_sinc_output_frames(kN44, kSr44, kSr48);
  check(exp48 == 48000, "dsplab_sinc_output_frames 44.1k->48k expected 48000, got " + std::to_string(exp48));

  // Verify invalid arg / insufficient capacity return codes
  size_t dummyWritten = 0;
  std::vector<float> midL(exp48), midR(exp48);
  check(dsplab_sinc_resample_stereo(nullptr, srcR.data(), kN44, kSr44, kSr48,
                                    midL.data(), midR.data(), exp48, &dummyWritten) < 0,
        "dsplab_sinc_resample_stereo null pointer must return negative");
  check(dsplab_sinc_resample_stereo(srcL.data(), srcR.data(), kN44, kSr44, kSr48,
                                    midL.data(), midR.data(), exp48 - 1, &dummyWritten) < 0,
        "dsplab_sinc_resample_stereo insufficient out_capacity must return negative");

  size_t written48 = 0;
  check(dsplab_sinc_resample_stereo(srcL.data(), srcR.data(), kN44, kSr44, kSr48,
                                    midL.data(), midR.data(), exp48, &written48) == 0,
        "dsplab_sinc_resample_stereo 44.1k->48k failed");
  check(written48 == 48000, "dsplab_sinc_resample_stereo written48 mismatch");

  const size_t expRt = dsplab_sinc_output_frames(written48, kSr48, kSr44);
  check(expRt == kN44, "dsplab_sinc_output_frames 48k->44.1k expected 44100");
  std::vector<float> rtL(expRt), rtR(expRt);
  size_t writtenRt = 0;
  check(dsplab_sinc_resample_stereo(midL.data(), midR.data(), written48, kSr48, kSr44,
                                    rtL.data(), rtR.data(), expRt, &writtenRt) == 0,
        "dsplab_sinc_resample_stereo 48k->44.1k failed");
  check(writtenRt == kN44, "dsplab_sinc_resample_stereo writtenRt mismatch");

  // Frame-0 phase alignment check
  check(std::fabs(rtL[0] - srcL[0]) < 1.0e-3f,
        "KaiserSincResampler frame-0 alignment drifted: got " + std::to_string(rtL[0]));

  double sigPow = 0.0;
  double errPow = 0.0;
  for (size_t i = 0; i < kN44; ++i) {
    check(std::isfinite(rtL[i]) && std::isfinite(rtR[i]), "KaiserSincResampler produced NaN/Inf");
    const double dl = static_cast<double>(rtL[i]) - static_cast<double>(srcL[i]);
    const double dr = static_cast<double>(rtR[i]) - static_cast<double>(srcR[i]);
    sigPow += static_cast<double>(srcL[i]) * srcL[i] + static_cast<double>(srcR[i]) * srcR[i];
    errPow += dl * dl + dr * dr;
  }
  const double snrDb = 10.0 * std::log10(sigPow / std::max(1.0e-20, errPow));
  check(snrDb > 65.0,
        "KaiserSincResampler 44.1k->48k->44.1k SNR expected > 65 dB, got " + std::to_string(snrDb) + " dB");
}

void testTransientPhaseVocoder() {
  constexpr double kTwoPi = 6.28318530717958647692528676655900576;
  constexpr double kSr = 48000.0;
  constexpr size_t kInFrames = 48000; // 1.0 s

  std::vector<float> inL(kInFrames), inR(kInFrames);
  for (size_t i = 0; i < kInFrames; ++i) {
    inL[i] = static_cast<float>(0.80 * std::sin(kTwoPi * 440.0 * static_cast<double>(i) / kSr));
    inR[i] = static_cast<float>(0.80 * std::cos(kTwoPi * 440.0 * static_cast<double>(i) / kSr));
  }

  // Radix-2 4096-pt FFT peak-bin helper (bin spacing = 48000 / 4096 = 11.71875 Hz, parabolic interp < 1 Hz)
  auto measureFftPeakFreqHz = [&](const float* signal, size_t startOffset) -> double {
    constexpr size_t kFftN = 4096;
    std::vector<std::complex<double>> buf(kFftN);
    for (size_t n = 0; n < kFftN; ++n) {
      const double w = 0.5 * (1.0 - std::cos(kTwoPi * static_cast<double>(n) / static_cast<double>(kFftN)));
      buf[n] = std::complex<double>(static_cast<double>(signal[startOffset + n]) * w, 0.0);
    }
    for (size_t i = 1, j = 0; i < kFftN; ++i) {
      size_t bit = kFftN >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
      if (i < j) std::swap(buf[i], buf[j]);
    }
    for (size_t len = 2; len <= kFftN; len <<= 1) {
      const double ang = -kTwoPi / static_cast<double>(len);
      const std::complex<double> wlen(std::cos(ang), std::sin(ang));
      for (size_t i = 0; i < kFftN; i += len) {
        std::complex<double> w(1.0, 0.0);
        for (size_t j = 0; j < len / 2; ++j) {
          const auto u = buf[i + j];
          const auto v = buf[i + j + len / 2] * w;
          buf[i + j] = u + v;
          buf[i + j + len / 2] = u - v;
          w *= wlen;
        }
      }
    }
    size_t peakBin = 1;
    double peakMag = 0.0;
    for (size_t k = 1; k < kFftN / 2; ++k) {
      const double m = std::abs(buf[k]);
      if (m > peakMag) {
        peakMag = m;
        peakBin = k;
      }
    }
    double delta = 0.0;
    if (peakBin > 1 && peakBin + 1 < kFftN / 2) {
      const double a = std::log(std::max(1.0e-12, std::abs(buf[peakBin - 1])));
      const double b = std::log(std::max(1.0e-12, std::abs(buf[peakBin])));
      const double c = std::log(std::max(1.0e-12, std::abs(buf[peakBin + 1])));
      const double denom = a - 2.0 * b + c;
      if (std::abs(denom) > 1.0e-12) {
        delta = 0.5 * (a - c) / denom;
      }
    }
    return (static_cast<double>(peakBin) + delta) * kSr / static_cast<double>(kFftN);
  };

  for (double ratio : {1.25, 0.80}) {
    const size_t expOut = dsplab_pvoc_output_frames(kInFrames, ratio);
    check(expOut == static_cast<size_t>(std::llround(static_cast<double>(kInFrames) * ratio)),
          "dsplab_pvoc_output_frames mismatch");
    std::vector<float> outL(expOut), outR(expOut);
    size_t written = 0;
    check(dsplab_pvoc_time_stretch_stereo(inL.data(), inR.data(), kInFrames, kSr, ratio,
                                          outL.data(), outR.data(), expOut, &written) == 0,
          "dsplab_pvoc_time_stretch_stereo failed");
    check(written == expOut, "dsplab_pvoc_time_stretch_stereo written count mismatch");

    double energy = 0.0;
    for (size_t i = 0; i < written; ++i) {
      check(std::isfinite(outL[i]) && std::isfinite(outR[i]), "TransientPhaseVocoder produced NaN/Inf");
      energy += static_cast<double>(outL[i]) * outL[i];
    }
    check(energy > 100.0, "TransientPhaseVocoder energy too low");

    const double estHz = measureFftPeakFreqHz(outL.data(), 4096);
    check(std::abs(estHz - 440.0) < 4.0,
          "TransientPhaseVocoder ratio=" + std::to_string(ratio) +
              " drifted from 440 Hz: got " + std::to_string(estHz) + " Hz");
  }

  // Verify transient drum/pluck burst survives 1.4x time-stretch cleanly
  std::vector<float> drumL(24000, 0.0f), drumR(24000, 0.0f);
  for (size_t hit : {4000u, 12000u, 19000u}) {
    for (size_t k = 0; k < 2000 && hit + k < drumL.size(); ++k) {
      const double t = static_cast<double>(k) / kSr;
      const float click = static_cast<float>(std::exp(-t * 45.0) * std::sin(kTwoPi * 180.0 * t));
      drumL[hit + k] += click;
      drumR[hit + k] += click;
    }
  }
  const size_t drumOutN = dsplab_pvoc_output_frames(drumL.size(), 1.4);
  std::vector<float> drumOutL(drumOutN), drumOutR(drumOutN);
  size_t drumWritten = 0;
  check(dsplab_pvoc_time_stretch_stereo(drumL.data(), drumR.data(), drumL.size(), kSr, 1.4,
                                        drumOutL.data(), drumOutR.data(), drumOutN, &drumWritten) == 0,
        "TransientPhaseVocoder drum stretch failed");
  float drumPeak = 0.0f;
  for (float v : drumOutL) {
    check(std::isfinite(v), "TransientPhaseVocoder drum output NaN/Inf");
    drumPeak = std::max(drumPeak, std::fabs(v));
  }
  check(drumPeak > 0.35f, "TransientPhaseVocoder smeared transient peak too low: " + std::to_string(drumPeak));
}

void testAuralMeasureAndStemEq() {
  constexpr double kPi = 3.14159265358979323846264338327950288;
  constexpr double kTwoPi = 6.28318530717958647692528676655900576;
  constexpr double kSr = 48000.0;

  // 1. BS.1770-4 Loudness:
  //    - 0 dBFS stereo 1 kHz sine -> 0.00 +- 0.15 LUFS (Stage 1 +0.691 dB @ 1 kHz cancels -0.691 offset)
  //    - -0.691 dBFS stereo 1 kHz sine -> -0.691 +- 0.15 LUFS
  //    - Bilinear retuning @ 44.1 kHz & two-stage gating invariance across trailing digital silence
  constexpr size_t kN = 168000; // 3.5 s @ 48 kHz
  const double calAmp = std::pow(10.0, -0.691 / 20.0);
  std::vector<float> sine1kFull(kN), sine1kCal(kN);
  for (size_t i = 0; i < kN; ++i) {
    const double s1k = std::sin(kTwoPi * 1000.0 * static_cast<double>(i) / kSr);
    sine1kFull[i] = static_cast<float>(s1k);
    sine1kCal[i] = static_cast<float>(calAmp * s1k);
  }

  dsplab_aural_metrics_t m1kFull{};
  check(dsplab_aural_measure_stereo(sine1kFull.data(), sine1kFull.data(), kN, 0, kN, kSr, &m1kFull) == 0,
        "dsplab_aural_measure_stereo 1 kHz 0 dBFS failed");
  check(std::abs(m1kFull.integrated_lufs - 0.0) <= 0.15,
        "BS.1770-4 0 dBFS stereo 1 kHz sine expected 0.00 +- 0.15 LUFS, got " +
            std::to_string(m1kFull.integrated_lufs));
  check(m1kFull.spectral_centroid_hz > 900.0 && m1kFull.spectral_centroid_hz < 1100.0,
        "1 kHz spectral centroid out of range: " + std::to_string(m1kFull.spectral_centroid_hz));

  dsplab_aural_metrics_t m1kCal{};
  check(dsplab_aural_measure_stereo(sine1kCal.data(), sine1kCal.data(), kN, 0, kN, kSr, &m1kCal) == 0,
        "dsplab_aural_measure_stereo calibrated 1 kHz failed");
  check(std::abs(m1kCal.integrated_lufs - (-0.691)) <= 0.15,
        "BS.1770-4 calibrated -0.691 dBFS 1 kHz stereo sine expected -0.691 +- 0.15 LUFS, got " +
            std::to_string(m1kCal.integrated_lufs));

  // Verify two-stage gating (-70 LUFS abs + -10 LU rel) rejects 2.0 s of trailing digital silence
  // (without gating, 2.0 s of silence drops 3.5 s loudness by ~1.9 LU to ~-2.6 LUFS; with BS.1770-4
  // gating, only the 3 straddling 400 ms transition blocks pass -10 LU, staying within 0.30 LU!)
  std::vector<float> gatedSine = sine1kCal;
  gatedSine.resize(kN + 96000, 0.0f);
  dsplab_aural_metrics_t mGated{};
  check(dsplab_aural_measure_stereo(gatedSine.data(), gatedSine.data(), gatedSine.size(),
                                    0, gatedSine.size(), kSr, &mGated) == 0,
        "dsplab_aural_measure_stereo gated sine failed");
  check(std::abs(mGated.integrated_lufs - m1kCal.integrated_lufs) < 0.30,
        "BS.1770-4 two-stage gate failed to reject digital silence: got " +
            std::to_string(mGated.integrated_lufs));

  // 2. +45 deg fs/4 cosine inter-sample True-Peak (> +2.5 dBTP, theoretical +3.01 dBTP)
  constexpr size_t kTpTotal = 16000;
  constexpr size_t kTpStart = 2000;
  constexpr size_t kTpEnd = 14000;
  std::vector<float> tpBuf(kTpTotal, 0.0f);
  for (size_t i = kTpStart; i < kTpEnd; ++i) {
    double env = 1.0;
    if (i - kTpStart < 64) {
      env = static_cast<double>(i - kTpStart) / 64.0;
    } else if (kTpEnd - 1 - i < 64) {
      env = static_cast<double>(kTpEnd - 1 - i) / 64.0;
    }
    tpBuf[i] = static_cast<float>(env * std::sqrt(2.0) * std::cos(0.5 * kPi * static_cast<double>(i) + 0.25 * kPi));
  }
  dsplab_aural_metrics_t mTp{};
  check(dsplab_aural_measure_stereo(tpBuf.data(), tpBuf.data(), kTpTotal, kTpStart, kTpEnd, kSr, &mTp) == 0,
        "dsplab_aural_measure_stereo True-Peak slice failed");
  check(mTp.true_peak_dbtp > 2.5 && mTp.true_peak_dbtp < 3.2,
        "4x True-Peak on +45 deg fs/4 cosine expected > +2.5 dBTP (~+3.01 dBTP), got " +
            std::to_string(mTp.true_peak_dbtp));
  check(mTp.true_peak_frame >= kTpStart && mTp.true_peak_frame < kTpEnd,
        "true_peak_frame fell outside [start_frame, end_frame)");
  check(mTp.analyzed_start_frame == kTpStart && mTp.analyzed_end_frame == kTpEnd,
        "analyzed_start_frame/end_frame mismatch");

  // 3. Zero-Phase Mid-Side Stem EQ (> 40 dB Mid vs Side isolation)
  constexpr size_t kStemN = 48000;
  std::vector<float> compL(kStemN), compR(kStemN);
  for (size_t i = 0; i < kStemN; ++i) {
    const float mid = static_cast<float>(0.45 * std::sin(kTwoPi * 440.0 * static_cast<double>(i) / kSr));
    const float side = static_cast<float>(0.45 * std::sin(kTwoPi * 1760.0 * static_cast<double>(i) / kSr));
    compL[i] = mid + side;
    compR[i] = mid - side;
  }

  auto dftAmp = [&](const std::vector<float>& buf, double freqHz) -> double {
    constexpr size_t s0 = 4800;
    constexpr size_t s1 = 43200;
    const double omega = kTwoPi * freqHz / kSr;
    double re = 0.0;
    double im = 0.0;
    for (size_t i = s0; i < s1; ++i) {
      const double ang = omega * static_cast<double>(i);
      re += static_cast<double>(buf[i]) * std::cos(ang);
      im -= static_cast<double>(buf[i]) * std::sin(ang);
    }
    return 2.0 * std::hypot(re, im) / static_cast<double>(s1 - s0);
  };

  std::vector<float> outMidL(kStemN), outMidR(kStemN);
  check(dsplab_stem_eq_mid_side(compL.data(), compR.data(), kStemN, kSr,
                                0.0f, 900.0f, 1.0f, 0.0f,
                                outMidL.data(), outMidR.data()) == 0,
        "dsplab_stem_eq_mid_side Mid extraction failed");
  const double midIsoDb =
      20.0 * std::log10(std::max(1.0e-12, dftAmp(outMidL, 440.0)) / std::max(1.0e-12, dftAmp(outMidL, 1760.0)));
  check(midIsoDb > 40.0,
        "Mid stem isolation expected > 40 dB, got " + std::to_string(midIsoDb) + " dB");

  std::vector<float> outSideL(kStemN), outSideR(kStemN);
  check(dsplab_stem_eq_mid_side(compL.data(), compR.data(), kStemN, kSr,
                                900.0f, 0.0f, 0.0f, 1.0f,
                                outSideL.data(), outSideR.data()) == 0,
        "dsplab_stem_eq_mid_side Side extraction failed");
  const double sideIsoDb =
      20.0 * std::log10(std::max(1.0e-12, dftAmp(outSideL, 1760.0)) / std::max(1.0e-12, dftAmp(outSideL, 440.0)));
  check(sideIsoDb > 40.0,
        "Side stem isolation expected > 40 dB, got " + std::to_string(sideIsoDb) + " dB");
}

void testWave6GlassBoxGatesE3ToE7() {
  constexpr double kTwoPi = 6.28318530717958647692528676655900576;
  constexpr double kSr = 48000.0;

  // ---- Gate E3: Closed-form [0, 1] <-> physical transfer functions & exact param readback ----
  {
    dsplab_synth_t* s = dsplab_synth_create(kSr, 256);
    check(s != nullptr, "Gate E3: dsplab_synth_create failed");
    check(std::fabs(dsplab_synth_get_param(s, DSPLAB_PARAM_PITCH_BEND_RANGE_SEMIS) - 48.0f) < 1e-6f,
          "Gate E3: default PITCH_BEND_RANGE_SEMIS must be 48.0f");

    for (uint32_t id = 0; id < dsplab::kNumSynthParams; ++id) {
      // Clamping checks at out-of-range normalized bounds
      check(std::fabs(dsplab_param_norm_to_phys(id, -0.5f) - dsplab_param_norm_to_phys(id, 0.0f)) < 1e-6f,
            "Gate E3: norm < 0 clamping failed for param " + std::to_string(id));
      check(std::fabs(dsplab_param_norm_to_phys(id, 1.5f) - dsplab_param_norm_to_phys(id, 1.0f)) < 1e-6f,
            "Gate E3: norm > 1 clamping failed for param " + std::to_string(id));

      const bool isStepped = (id == 0 || id == 15 || id == 16);
      if (!isStepped) {
        float prevPhys = -1.0e30f;
        for (int step = 0; step <= 20; ++step) {
          const float norm = static_cast<float>(step) / 20.0f;
          const float phys = dsplab_param_norm_to_phys(id, norm);
          const float rtNorm = dsplab_param_phys_to_norm(id, phys);
          check(std::fabs(rtNorm - norm) < 1.0e-5f,
                "Gate E3: continuous norm->phys->norm round-trip >= 1e-5 for param " + std::to_string(id) +
                    " at norm=" + std::to_string(norm) + ", got " + std::to_string(rtNorm));
          check(phys > prevPhys, "Gate E3: non-monotonic norm_to_phys for param " + std::to_string(id));
          prevPhys = phys;

          dsplab_synth_set_param(s, static_cast<dsplab_param_id_t>(id), phys);
          const float readback = dsplab_synth_get_param(s, id);
          check(std::fabs(readback - phys) < 1.0e-6f,
                "Gate E3: dsplab_synth_get_param readback mismatch for param " + std::to_string(id));
        }
      } else {
        const int numSteps = (id == 0) ? 2 : ((id == 15) ? 1 : 6);
        for (int step = 0; step <= numSteps; ++step) {
          const float norm = static_cast<float>(step) / static_cast<float>(numSteps);
          const float phys = dsplab_param_norm_to_phys(id, norm);
          const float rtNorm = dsplab_param_phys_to_norm(id, phys);
          check(std::fabs(rtNorm - norm) < 1.0e-5f,
                "Gate E3: stepped norm->phys->norm round-trip >= 1e-5 for param " + std::to_string(id));
          dsplab_synth_set_param(s, static_cast<dsplab_param_id_t>(id), phys);
          const float readback = dsplab_synth_get_param(s, id);
          check(std::fabs(readback - phys) < 1.0e-6f,
                "Gate E3: stepped dsplab_synth_get_param readback mismatch for param " + std::to_string(id));
        }
      }
    }
    dsplab_synth_destroy(s);
  }

  // ---- Gate E4: Sample-accurate sub-block event dispatch via dsplab_synth_render_events ----
  {
    constexpr size_t kFrames = 1200;
    dsplab_synth_t* sEvt = dsplab_synth_create(kSr, 256);
    dsplab_synth_t* sRef = dsplab_synth_create(kSr, 256);

    const std::vector<dsplab_scheduled_event_t> evts = {
        {173, DSPLAB_EVT_NOTE_ON_CH, 1, 60, 0.85f, 0.0f, 0.0f},
        {250, DSPLAB_EVT_PARAM_SET, 0, DSPLAB_PARAM_CUTOFF_HZ, 900.0f, 0.0f, 0.0f},
        {411, DSPLAB_EVT_PARAM_SET, 0, DSPLAB_PARAM_CUTOFF_HZ, 3600.0f, 0.0f, 0.0f},
        {619, DSPLAB_EVT_CH_EXPR, 1, 0, 0.125f, 0.4f, 0.5f},
        {907, DSPLAB_EVT_NOTE_OFF_CH, 1, 60, 0.0f, 0.0f, 0.0f},
    };

    std::vector<float> evtL(kFrames, 99.0f), evtR(kFrames, 99.0f);
    check(dsplab_synth_render_events(sEvt, evts.data(), evts.size(), evtL.data(), evtR.data(), kFrames) == 0,
          "Gate E4: dsplab_synth_render_events failed");

    // Pre-onset frames [0, 173) must be exact zero; frame >= 173 must produce audible signal
    float preOnsetPeak = 0.0f;
    for (size_t i = 0; i < 173; ++i) {
      preOnsetPeak = std::max({preOnsetPeak, std::fabs(evtL[i]), std::fabs(evtR[i])});
    }
    check(preOnsetPeak == 0.0f, "Gate E4: expected exact silence prior to frame_offset=173");
    float activeEnergy = 0.0f;
    for (size_t i = 173; i < 900; ++i) {
      activeEnergy += evtL[i] * evtL[i];
    }
    check(activeEnergy > 0.1f, "Gate E4: expected audible signal after scheduled NoteOnCh");

    // Manual sub-span reference render must match bit-for-bit
    std::vector<float> refL(kFrames, 0.0f), refR(kFrames, 0.0f);
    dsplab_synth_process(sRef, refL.data(), refR.data(), 173);
    dsplab_synth_note_on_ch(sRef, 1, 60, 0.85f);
    dsplab_synth_process(sRef, refL.data() + 173, refR.data() + 173, 250 - 173);
    dsplab_synth_set_param(sRef, DSPLAB_PARAM_CUTOFF_HZ, 900.0f);
    dsplab_synth_process(sRef, refL.data() + 250, refR.data() + 250, 411 - 250);
    dsplab_synth_set_param(sRef, DSPLAB_PARAM_CUTOFF_HZ, 3600.0f);
    dsplab_synth_process(sRef, refL.data() + 411, refR.data() + 411, 619 - 411);
    dsplab_synth_set_ch_expression(sRef, 1, 0.125f, 0.4f, 0.5f);
    dsplab_synth_process(sRef, refL.data() + 619, refR.data() + 619, 907 - 619);
    dsplab_synth_note_off_ch(sRef, 1, 60);
    dsplab_synth_process(sRef, refL.data() + 907, refR.data() + 907, kFrames - 907);

    float maxDiff = 0.0f;
    for (size_t i = 0; i < kFrames; ++i) {
      maxDiff = std::max({maxDiff, std::fabs(evtL[i] - refL[i]), std::fabs(evtR[i] - refR[i])});
    }
    check(maxDiff == 0.0f, "Gate E4: render_events diverged from exact sub-span reference: " + std::to_string(maxDiff));

    dsplab_synth_destroy(sEvt);
    dsplab_synth_destroy(sRef);
  }

  // ---- Gate E5: MPE Member-Channel Isolation (same note 60 on ch 2 & ch 3), CC64, & SeekFlush ----
  {
    dsplab_synth_t* s = dsplab_synth_create(kSr, 256);
    dsplab_synth_set_param(s, DSPLAB_PARAM_WAVEFORM, 0.0f); // pure Sine for exact frequency separation
    dsplab_synth_set_param(s, DSPLAB_PARAM_CUTOFF_HZ, 16000.0f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_RESONANCE_Q, 0.707f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_FILTER_ENV_AMT, 0.0f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_LFO_DEPTH, 0.0f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_DRIVE, 1.0f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_DELAY_MIX, 0.0f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_ATTACK_SEC, 0.002f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_DECAY_SEC, 0.01f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_SUSTAIN_LEVEL, 1.0f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_RELEASE_SEC, 0.02f);
    dsplab_synth_set_param(s, DSPLAB_PARAM_PITCH_BEND_RANGE_SEMIS, 48.0f);
    dsplab_synth_reset(s);

    auto measureToneAmp = [&](const std::vector<float>& buf, size_t s0, size_t s1, double freqHz) -> double {
      const double omega = kTwoPi * freqHz / kSr;
      const double invN = 1.0 / static_cast<double>(s1 - s0);
      double re = 0.0;
      double im = 0.0;
      for (size_t i = s0; i < s1; ++i) {
        const double w = 0.5 * (1.0 - std::cos(kTwoPi * static_cast<double>(i - s0) * invN));
        const double ang = omega * static_cast<double>(i);
        re += static_cast<double>(buf[i]) * w * std::cos(ang);
        im -= static_cast<double>(buf[i]) * w * std::sin(ang);
      }
      return 4.0 * std::hypot(re, im) * invN;
    };

    // Frame 0: CC64 down, Note 60 on ch 2 (+0.25 -> +12 st = 523.251 Hz) AND Note 60 on ch 3 (-0.25 -> -12 st = 130.813 Hz)
    // Frame 4800: NoteOffCh on ch 2 while CC64 held -> ch 2 stays sustained!
    // Frame 9600: Lift CC64 -> ch 2 releases while ch 3 stays active!
    // Frame 14400: SeekFlush -> smooth ~3 ms fade to 0.0!
    constexpr size_t kTotal = 15200;
    const std::vector<dsplab_scheduled_event_t> mpeEvts = {
        {0, DSPLAB_EVT_SUSTAIN, 0, 1, 0.0f, 0.0f, 0.0f},
        {0, DSPLAB_EVT_NOTE_ON_CH, 2, 60, 0.8f, 0.0f, 0.0f},
        {0, DSPLAB_EVT_CH_EXPR, 2, 0, 0.25f, 0.0f, 0.0f},
        {0, DSPLAB_EVT_NOTE_ON_CH, 3, 60, 0.8f, 0.0f, 0.0f},
        {0, DSPLAB_EVT_CH_EXPR, 3, 0, -0.25f, 0.0f, 0.0f},
        {4800, DSPLAB_EVT_NOTE_OFF_CH, 2, 60, 0.0f, 0.0f, 0.0f},
        {9600, DSPLAB_EVT_SUSTAIN, 0, 0, 0.0f, 0.0f, 0.0f},
        {14400, DSPLAB_EVT_SEEK_FLUSH, 0, 0, 0.0f, 0.0f, 0.0f},
    };

    std::vector<float> outL(kTotal, 0.0f), outR(kTotal, 0.0f);
    check(dsplab_synth_render_events(s, mpeEvts.data(), mpeEvts.size(), outL.data(), outR.data(), kTotal) == 0,
          "Gate E5: dsplab_synth_render_events failed");

    const double fC4 = 261.6255653;
    const double fC5 = fC4 * 2.0; // ch 2 (+12 st)
    const double fC3 = fC4 * 0.5; // ch 3 (-12 st)

    // Window 1 [1000, 4600): both ch 2 (C5) and ch 3 (C3) active, unbent C4 absent
    const double w1Hi = measureToneAmp(outL, 1000, 4600, fC5);
    const double w1Lo = measureToneAmp(outL, 1000, 4600, fC3);
    const double w1Mid = measureToneAmp(outL, 1000, 4600, fC4);
    check(w1Hi > 0.06 && w1Lo > 0.06 && w1Mid < 0.005,
          "Gate E5: MPE same-note ch 2 (+12 st) & ch 3 (-12 st) failed isolation: hi=" + std::to_string(w1Hi) +
              ", lo=" + std::to_string(w1Lo) + ", mid=" + std::to_string(w1Mid));

    // Window 2 [6000, 9400): ch 2 held by CC64 after NoteOffCh, both still sounding
    const double w2Hi = measureToneAmp(outL, 6000, 9400, fC5);
    const double w2Lo = measureToneAmp(outL, 6000, 9400, fC3);
    check(w2Hi > 0.06 && w2Lo > 0.06,
          "Gate E5: CC64 sustain failed to hold released ch 2 voice");

    // Window 3 [11500, 14200): CC64 lifted -> ch 2 decayed, ch 3 still sounding!
    const double w3Hi = measureToneAmp(outL, 11500, 14200, fC5);
    const double w3Lo = measureToneAmp(outL, 11500, 14200, fC3);
    check(w3Hi < 0.005 && w3Lo > 0.06,
          "Gate E5: lifting CC64 should release ch 2 while keeping active ch 3 sounding: hi=" +
              std::to_string(w3Hi) + ", lo=" + std::to_string(w3Lo));

    // Post-SeekFlush [14650, 15200): exact silence after ~3 ms (144-sample) fade
    float postFlushPeak = 0.0f;
    for (size_t i = 14650; i < kTotal; ++i) {
      postFlushPeak = std::max({postFlushPeak, std::fabs(outL[i]), std::fabs(outR[i])});
    }
    check(postFlushPeak == 0.0f,
          "Gate E5: scheduled SeekFlush must reach exact zero after 3 ms ramp, got " + std::to_string(postFlushPeak));

    dsplab_synth_destroy(s);
  }

  // ---- Gate E6: Lossless export_snapshot / import_snapshot bit-identical render ----
  {
    dsplab_synth_t* sA = dsplab_synth_create(kSr, 256);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_WAVEFORM, 2.0f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_CUTOFF_HZ, 2350.0f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_RESONANCE_Q, 3.4f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_ATTACK_SEC, 0.015f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_DECAY_SEC, 0.25f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_SUSTAIN_LEVEL, 0.6f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_RELEASE_SEC, 0.35f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_DELAY_TIME_SEC, 0.19f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_DELAY_FEEDBACK, 0.4f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_DELAY_MIX, 0.22f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_MASTER_GAIN, 0.42f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_FILTER_ENV_AMT, 0.55f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_LFO_RATE_HZ, 3.7f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_LFO_DEPTH, 0.14f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_DRIVE, 2.3f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_FILTER_TYPE, 1.0f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_UNISON_VOICES, 3.0f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_UNISON_DETUNE_CENTS, 16.0f);
    dsplab_synth_set_param(sA, DSPLAB_PARAM_PITCH_BEND_RANGE_SEMIS, 24.0f);
    dsplab_synth_reset(sA);

    dsplab_preset_snapshot_t snap{};
    check(dsplab_synth_export_snapshot(sA, &snap) == 0, "Gate E6: export_snapshot failed");
    check(snap.values[19] == 0.0f, "Gate E6: reserved snapshot slot 19 must be 0.0f");

    dsplab_synth_t* sB = dsplab_synth_create(kSr, 256);
    check(dsplab_synth_import_snapshot(sB, &snap) == 0, "Gate E6: import_snapshot failed");

    // Corrupted NaN snapshot must be rejected cleanly
    dsplab_preset_snapshot_t badSnap = snap;
    badSnap.values[1] = std::numeric_limits<float>::quiet_NaN();
    check(dsplab_synth_import_snapshot(sB, &badSnap) < 0, "Gate E6: NaN snapshot should return error < 0");

    const std::vector<dsplab_scheduled_event_t> seq = {
        {0, DSPLAB_EVT_NOTE_ON_CH, 2, 57, 0.85f, 0.0f, 0.0f},
        {0, DSPLAB_EVT_CH_EXPR, 2, 0, 0.5f, 0.25f, 0.4f},
        {120, DSPLAB_EVT_NOTE_ON_CH, 3, 64, 0.80f, 0.0f, 0.0f},
        {1400, DSPLAB_EVT_NOTE_OFF_CH, 2, 57, 0.0f, 0.0f, 0.0f},
        {1600, DSPLAB_EVT_NOTE_OFF_CH, 3, 64, 0.0f, 0.0f, 0.0f},
    };
    constexpr size_t kSnapFrames = 2400;
    std::vector<float> aL(kSnapFrames), aR(kSnapFrames), bL(kSnapFrames), bR(kSnapFrames);
    check(dsplab_synth_render_events(sA, seq.data(), seq.size(), aL.data(), aR.data(), kSnapFrames) == 0,
          "Gate E6: sA render failed");
    check(dsplab_synth_render_events(sB, seq.data(), seq.size(), bL.data(), bR.data(), kSnapFrames) == 0,
          "Gate E6: sB render failed");

    float snapDiff = 0.0f;
    float snapEnergy = 0.0f;
    for (size_t i = 0; i < kSnapFrames; ++i) {
      snapDiff = std::max({snapDiff, std::fabs(aL[i] - bL[i]), std::fabs(aR[i] - bR[i])});
      snapEnergy += aL[i] * aL[i];
    }
    check(snapEnergy > 1.0f, "Gate E6: snapshot render produced unexpected silence");
    check(snapDiff == 0.0f, "Gate E6: imported snapshot did not render bit-identically: diff=" + std::to_string(snapDiff));

    dsplab_synth_destroy(sA);
    dsplab_synth_destroy(sB);
  }

  // ---- Gate E7: Dynamic FX bypass topology, PDC latency 72 -> 0, & FDN tail bounds ----
  {
    dsplab_fx_t* fx = dsplab_fx_create(kSr, 256);
    check(fx != nullptr, "Gate E7: dsplab_fx_create failed");
    check(dsplab_fx_get_bypass_mask(fx) == 0u, "Gate E7: initial bypass mask must be 0");
    check(dsplab_fx_latency_samples(fx) == 72u,
          "Gate E7: expected 72-sample limiter PDC latency @ 48 kHz, got " +
              std::to_string(dsplab_fx_latency_samples(fx)));
    const size_t fullTail = dsplab_fx_tail_samples(fx);

    // Bypass chorus (bit 0), phaser (bit 1), and reverb (bit 3); keep lookahead limiter (bit 2) active
    const uint32_t limOnlyMask = DSPLAB_FX_BYPASS_CHORUS | DSPLAB_FX_BYPASS_PHASER | DSPLAB_FX_BYPASS_FDN_REVERB;
    dsplab_fx_set_bypass_mask(fx, limOnlyMask);
    check(dsplab_fx_get_bypass_mask(fx) == limOnlyMask, "Gate E7: bypass mask readback mismatch");
    check(dsplab_fx_latency_samples(fx) == 72u, "Gate E7: limiter active latency must remain 72");
    check(dsplab_fx_tail_samples(fx) < fullTail,
          "Gate E7: bypassing FDN reverb (bit 3) must exclude reverb tail from tailSamples()");

    std::vector<float> impIn(256, 0.0f), impOutL(256, 0.0f), impOutR(256, 0.0f);
    impIn[0] = 0.5f;
    dsplab_fx_reset(fx);
    dsplab_fx_process(fx, impIn.data(), impIn.data(), impOutL.data(), impOutR.data(), impIn.size());
    size_t peakIdxActive = 0;
    float peakValActive = 0.0f;
    for (size_t i = 0; i < impOutL.size(); ++i) {
      if (std::fabs(impOutL[i]) > peakValActive) {
        peakValActive = std::fabs(impOutL[i]);
        peakIdxActive = i;
      }
    }
    check(peakIdxActive == 72u && peakValActive > 0.45f,
          "Gate E7: limiter-active impulse peak expected at frame 72, got frame " + std::to_string(peakIdxActive));

    // Now bypass bit 2 (comp/limiter) as well -> latency switches 72 -> 0 and impulse lands at frame 0!
    const uint32_t allBypassMask = limOnlyMask | DSPLAB_FX_BYPASS_COMP_LIMITER;
    dsplab_fx_set_bypass_mask(fx, allBypassMask);
    check(dsplab_fx_latency_samples(fx) == 0u,
          "Gate E7: bypassing bit 2 (limiter) must switch latencySamples() to 0");
    check(dsplab_fx_tail_samples(fx) == 0u,
          "Gate E7: bypassing both limiter & reverb must report 0 tailSamples()");

    std::fill(impOutL.begin(), impOutL.end(), 0.0f);
    std::fill(impOutR.begin(), impOutR.end(), 0.0f);
    dsplab_fx_reset(fx);
    dsplab_fx_process(fx, impIn.data(), impIn.data(), impOutL.data(), impOutR.data(), impIn.size());
    check(std::fabs(impOutL[0] - 0.5f) < 1.0e-6f && std::fabs(impOutL[72]) == 0.0f,
          "Gate E7: limiter-bypassed impulse must land at exact frame 0");

    dsplab_fx_destroy(fx);
  }
}

void testWave7MusicalTransportAndGateE9() {
  constexpr double kSr = 48000.0;
  constexpr double kTwoPi = 6.28318530717958647692;

  auto measureToneAmp = [&](const std::vector<float>& sig, size_t startFrame, size_t endFrame, double freqHz) {
    const double omega = kTwoPi * freqHz / kSr;
    const double invN = 1.0 / static_cast<double>(std::max<size_t>(1, endFrame - startFrame));
    double re = 0.0;
    double im = 0.0;
    for (size_t i = startFrame; i < endFrame; ++i) {
      const double w = 0.5 * (1.0 - std::cos(kTwoPi * static_cast<double>(i - startFrame) * invN));
      const double ang = omega * static_cast<double>(i);
      re += static_cast<double>(sig[i]) * w * std::cos(ang);
      im -= static_cast<double>(sig[i]) * w * std::sin(ang);
    }
    return 4.0 * std::hypot(re, im) * invN;
  };

  // ---- 1. Zero Rational Clock Drift across 1 Hour (172,800,000 frames @ 48 kHz, 120.0 BPM) ----
  {
    dsplab_transport_t* t = dsplab_transport_create(kSr, 4096);
    check(t != nullptr, "Wave 7: dsplab_transport_create failed");
    dsplab_transport_set_tempo(t, 120.0, 4);

    // Reject invalid pattern definitions cleanly
    dsplab_pattern_note_t dummyNote{0, 1000, 60, 0.8f};
    check(dsplab_transport_stage_pattern(t, 99, 0, &dummyNote, 1, 0) < 0,
          "Wave 7: stage_pattern must reject length_milli_qn <= 0");
    check(dsplab_transport_stage_pattern(t, 99, 4000, &dummyNote, 33, 0) < 0,
          "Wave 7: stage_pattern must reject num_notes > 32");

    // Step irregular prime + audio blocks first, then clock-only blocks to 172,800,000 total frames (3600 sec)
    constexpr uint64_t kOneHourFrames = 172800000ULL;
    std::vector<float> scratchL(513, 0.0f), scratchR(513, 0.0f);
    uint64_t done = 0;
    for (int i = 0; i < 64; ++i) {
      const size_t step = (i % 2 == 0) ? 257 : 513;
      dsplab_transport_process(t, scratchL.data(), scratchR.data(), step);
      done += step;
    }
    while (done < kOneHourFrames) {
      const size_t step = static_cast<size_t>(std::min<uint64_t>(kOneHourFrames - done, 1000000ULL));
      dsplab_transport_process(t, nullptr, nullptr, step);
      done += step;
    }

    dsplab_transport_state_t st{};
    dsplab_transport_get_state(t, &st);
    check(st.hardware_frames == kOneHourFrames,
          "Wave 7: expected 172,800,000 hardware_frames, got " + std::to_string(st.hardware_frames));
    check(st.arrangement_milli_qn == 7200000LL,
          "Wave 7: zero-drift clock expected exact 7,200,000 milli_qn after 1 hour, got " +
              std::to_string(st.arrangement_milli_qn));
    check(st.current_bar == 1800,
          "Wave 7: expected exact current_bar == 1800 after 1 hour @ 120 BPM 4/4, got " +
              std::to_string(st.current_bar));
    dsplab_transport_destroy(t);

    // Also verify non-integer-beat-frame tempo: 128.0 BPM @ 44,100 Hz for 1 hour (158,760,000 frames -> 7,680,000 milli_qn)
    dsplab_transport_t* t44 = dsplab_transport_create(44100.0, 1024);
    dsplab_transport_set_tempo(t44, 128.0, 4);
    constexpr uint64_t kHour44 = 158760000ULL;
    uint64_t done44 = 0;
    while (done44 < kHour44) {
      const size_t step = static_cast<size_t>(std::min<uint64_t>(kHour44 - done44, 99991ULL));
      dsplab_transport_process(t44, nullptr, nullptr, step);
      done44 += step;
    }
    dsplab_transport_state_t st44{};
    dsplab_transport_get_state(t44, &st44);
    check(st44.hardware_frames == kHour44 && st44.arrangement_milli_qn == 7680000LL && st44.current_bar == 1920,
          "Wave 7: 128 BPM @ 44.1 kHz 1-hour rational clock drifted: milli_qn=" +
              std::to_string(st44.arrangement_milli_qn));
    dsplab_transport_destroy(t44);
  }

  // ---- 2. Mid-Block Bar-Quantized Pattern Handoff @ Exact Frame 96,000 with Prime 257-Frame Blocks ----
  {
    // Pattern 1: C3 (MIDI 48, 130.8128 Hz), Pattern 2: F#5 (MIDI 78, 739.9888 Hz — irrational 4*sqrt(2) ratio to C3!)
    const dsplab_pattern_note_t pat1Note{0, 3500, 48, 0.85f};
    const dsplab_pattern_note_t pat2Note{0, 3500, 78, 0.85f};
    constexpr size_t kTotalFrames = 104000; // crosses Bar 2 boundary at exact frame 96,000

    auto renderWithBlockSize = [&](size_t blockSize, bool inspectMidBlockState) {
      dsplab_transport_t* t = dsplab_transport_create(kSr, 1024);
      dsplab_transport_set_tempo(t, 120.0, 4);
      // Reduce release & delay so spectral separation across the bar boundary is razor-sharp
      // (while using pure public C ABI for transport commands)
      check(dsplab_transport_stage_pattern(t, 1u, 4000, &pat1Note, 1, 1) == 0,
            "Wave 7: stage_pattern 1 failed");
      check(dsplab_transport_stage_pattern(t, 2u, 4000, &pat2Note, 1, 1) == 0,
            "Wave 7: stage_pattern 2 failed");

      dsplab_transport_state_t stInit{};
      dsplab_transport_get_state(t, &stInit);
      check(stInit.active_pattern_id == 1u && stInit.pending_pattern_id == 2u,
            "Wave 7: initial active/pending pattern IDs must be 1 and 2");

      std::vector<float> outL(kTotalFrames, 0.0f), outR(kTotalFrames, 0.0f);
      size_t pos = 0;
      while (pos < kTotalFrames) {
        const size_t n = std::min(blockSize, kTotalFrames - pos);
        if (inspectMidBlockState && pos + n > 96000 && pos < 96000) {
          // Block [95861, 96118) straddles exact bar boundary 96,000!
          dsplab_transport_state_t stBefore{};
          dsplab_transport_get_state(t, &stBefore);
          check(stBefore.current_bar == 0 && stBefore.active_pattern_id == 1u && stBefore.pending_pattern_id == 2u,
                "Wave 7: pre-boundary block must still report bar 0 & active pattern 1");
        }
        dsplab_transport_process(t, outL.data() + pos, outR.data() + pos, n);
        if (inspectMidBlockState && pos < 96000 && pos + n >= 96000) {
          dsplab_transport_state_t stAfter{};
          dsplab_transport_get_state(t, &stAfter);
          check(stAfter.current_bar == 1 && stAfter.active_pattern_id == 2u && stAfter.pending_pattern_id == 0u,
                "Wave 7: post-boundary block must report bar 1, active pattern 2, pending 0");
        }
        pos += n;
      }
      dsplab_transport_destroy(t);
      return std::pair{outL, outR};
    };

    auto [l257, r257] = renderWithBlockSize(257, true);
    auto [l500, r500] = renderWithBlockSize(500, false); // 96,000 is an exact multiple of 500
    auto [l1, r1] = renderWithBlockSize(1, false);       // 1-sample reference

    float maxDiff257Vs1 = 0.0f;
    float maxDiff257Vs500 = 0.0f;
    for (size_t i = 0; i < kTotalFrames; ++i) {
      check(std::isfinite(l257[i]) && std::isfinite(r257[i]), "Wave 7: non-finite sample in transport render");
      maxDiff257Vs1 = std::max({maxDiff257Vs1, std::fabs(l257[i] - l1[i]), std::fabs(r257[i] - r1[i])});
      maxDiff257Vs500 = std::max({maxDiff257Vs500, std::fabs(l257[i] - l500[i]), std::fabs(r257[i] - r500[i])});
    }
    check(maxDiff257Vs1 == 0.0f && maxDiff257Vs500 == 0.0f,
          "Wave 7: mid-block 257-frame bar handoff must be bit-identical to 1-frame & 500-frame renders, diff=" +
              std::to_string(maxDiff257Vs1));

    const double fC3 = 440.0 * std::pow(2.0, (48.0 - 69.0) / 12.0);
    const double fFs5 = 440.0 * std::pow(2.0, (78.0 - 69.0) / 12.0);
    // Pattern 1 note ended at 3500 milli_qn (frame 84,000); Pattern 2 F#5 MUST NOT start before frame 96,000!
    const double fs5Before96k = measureToneAmp(l257, 90000, 96000, fFs5);
    const double c3Bar1 = measureToneAmp(l257, 4000, 12000, fC3);
    const double fs5After96k = measureToneAmp(l257, 96500, 102500, fFs5);
    check(c3Bar1 > 0.04, "Wave 7: Pattern 1 C3 must sound during bar 0, amp=" + std::to_string(c3Bar1));
    check(fs5Before96k < 5.0e-4,
          "Wave 7: Pattern 2 F#5 must not leak before exact bar boundary frame 96,000, amp=" +
              std::to_string(fs5Before96k));
    check(fs5After96k > 0.03,
          "Wave 7: Pattern 2 F#5 must trigger at bar boundary frame 96,000, amp=" + std::to_string(fs5After96k));
  }

  // ---- 3. Human Takeover Mutes Channel-1 Accompaniment While Keeping Channel-0 Human Chord Audible ----
  {
    dsplab::MusicalTransport tr;
    tr.prepare(kSr, 256);
    dsplab::SynthParams sp = tr.synth().params();
    sp.delayMix = 0.0f;
    sp.releaseSec = 0.02f; // fast 20 ms release (960 frames) so muted ch-1 accompaniment decays rapidly
    sp.lfoDepth = 0.0f;
    sp.filterEnvAmount = 0.0f;
    sp.cutoffHz = 5000.0f;
    tr.synth().setParams(sp);
    tr.synth().reset();
    tr.setTempo(120.0, 4);

    // Accompaniment plays F#5 (MIDI 78, non-harmonic to C-major triad) + repeated 16th triggers
    const std::array<dsplab::PatternNote, 4> accompNotes = {{
        {0, 200, 78, 0.85f},
        {250, 200, 78, 0.85f},
        {500, 200, 78, 0.85f},
        {750, 200, 78, 0.85f},
    }};
    check(tr.stagePattern(10u, 1000, accompNotes.data(), accompNotes.size(), false) == 0,
          "Wave 7: stagePattern accompaniment failed");

    // Human plays C3 major triad (48, 52, 55) on channel 0
    tr.humanNoteOn(48, 0.85f);
    tr.humanNoteOn(52, 0.80f);
    tr.humanNoteOn(55, 0.80f);

    std::vector<float> preL(3000), preR(3000);
    tr.process(preL.data(), preR.data(), preL.size());

    const double fC3 = 440.0 * std::pow(2.0, (48.0 - 69.0) / 12.0);
    const double fE3 = 440.0 * std::pow(2.0, (52.0 - 69.0) / 12.0);
    const double fFs5 = 440.0 * std::pow(2.0, (78.0 - 69.0) / 12.0);
    const double preHumanAmp = measureToneAmp(preL, 1000, 3000, fC3) + measureToneAmp(preL, 1000, 3000, fE3);
    const double preAccompAmp = measureToneAmp(preL, 1000, 3000, fFs5);
    check(preHumanAmp > 0.08 && preAccompAmp > 0.04,
          "Wave 7: both human chord and accompaniment should be audible before takeover");

    // Engage human takeover -> releases ch 1 immediately and suppresses upcoming ch-1 16th triggers!
    tr.setHumanTakeover(true);
    check(tr.state().humanTakeoverActive == 1, "Wave 7: humanTakeoverActive state must be 1");

    // Advance 12,000 frames (crosses multiple 250-milli_qn pattern trigger points at 6,000 & 12,000 frames!)
    std::vector<float> postL(12000), postR(12000);
    tr.process(postL.data(), postR.data(), postL.size());

    const double postHumanAmp = measureToneAmp(postL, 3000, 11000, fC3) + measureToneAmp(postL, 3000, 11000, fE3);
    const double postAccompAmp = measureToneAmp(postL, 3000, 11000, fFs5);
    check(postHumanAmp > 0.08,
          "Wave 7: human chord on channel 0 must remain audible during human takeover, amp=" +
              std::to_string(postHumanAmp));
    check(postAccompAmp < 1.0e-3,
          "Wave 7: accompaniment on channel 1 must be muted & suppressed during human takeover, amp=" +
              std::to_string(postAccompAmp));
  }

  // ---- 4. Gate E9 Fault-Injected XRUN Overload Recovery (notifyOverload(1024)) & panic() ----
  {
    dsplab_transport_t* t = dsplab_transport_create(kSr, 512);
    dsplab_transport_set_tempo(t, 120.0, 4);

    const dsplab_pattern_note_t pat[2] = {
        {0, 2000, 60, 0.9f},
        {2000, 2000, 67, 0.9f},
    };
    check(dsplab_transport_stage_pattern(t, 7u, 4000, pat, 2, 0) == 0,
          "Gate E9: stage_pattern failed");
    dsplab_transport_human_note_on(t, 48, 0.85f);

    // Render 4,096 frames so voices & delay lines carry non-trivial energy
    std::vector<float> preL(4096), preR(4096);
    dsplab_transport_process(t, preL.data(), preR.data(), preL.size());

    float lastPreL = preL.back();
    float lastPreR = preR.back();
    for (int step = 0; step < 128 && std::fabs(lastPreL) < 0.06f; ++step) {
      dsplab_transport_process(t, &lastPreL, &lastPreR, 1);
    }
    dsplab_transport_state_t stPre{};
    dsplab_transport_get_state(t, &stPre);

    // Inject synthetic 1024-frame callback XRUN / overload (>= 512 triggers click-free seekFlush!)
    dsplab_transport_notify_overload(t, 1024u);

    dsplab_transport_state_t stPost{};
    dsplab_transport_get_state(t, &stPost);
    check(stPost.hardware_frames == stPre.hardware_frames + 1024ULL,
          "Gate E9: notifyOverload(1024) must advance hardware_frames by exact 1024");
    const int64_t expectedMilliQn = static_cast<int64_t>((stPost.hardware_frames * 120000ULL) / (60ULL * 48000ULL));
    check(stPost.arrangement_milli_qn == expectedMilliQn,
          "Gate E9: notifyOverload(1024) must preserve exact rational bar phase, expected " +
              std::to_string(expectedMilliQn) + " got " + std::to_string(stPost.arrangement_milli_qn));
    check(stPost.overload_recoveries == 1u,
          "Gate E9: overload_recoveries must increment to 1");

    std::vector<float> recL(512), recR(512);
    dsplab_transport_process(t, recL.data(), recR.data(), recL.size());
    for (size_t i = 0; i < recL.size(); ++i) {
      check(std::isfinite(recL[i]) && std::isfinite(recR[i]), "Gate E9: recovery output non-finite");
    }
    // Click-free ~3 ms seekFlush ramp starts smoothly from lastPreL and reaches exact 0.0f after ~144 frames
    check(std::fabs(recL[0] - lastPreL) < 0.02f,
          "Gate E9: notifyOverload(1024) seekFlush must prevent step discontinuity, jump=" +
              std::to_string(std::fabs(recL[0] - lastPreL)));
    float tailAfterRamp = 0.0f;
    for (size_t i = 200; i < recL.size(); ++i) {
      tailAfterRamp = std::max({tailAfterRamp, std::fabs(recL[i]), std::fabs(recR[i])});
    }
    check(tailAfterRamp == 0.0f,
          "Gate E9: post-overload seekFlush tail must reach exact zero before next onset, got " +
              std::to_string(tailAfterRamp));

    // Re-excite human notes, then verify panic() immediately zeroes sample 0!
    dsplab_transport_human_note_on(t, 55, 1.0f);
    dsplab_transport_human_note_on(t, 62, 1.0f);
    dsplab_transport_process(t, recL.data(), recR.data(), recL.size());
    dsplab_transport_panic(t);

    std::vector<float> panicL(256, 1.0f), panicR(256, 1.0f);
    dsplab_transport_process(t, panicL.data(), panicR.data(), panicL.size());
    float panicPeak = 0.0f;
    for (size_t i = 0; i < panicL.size(); ++i) {
      panicPeak = std::max({panicPeak, std::fabs(panicL[i]), std::fabs(panicR[i])});
    }
    check(panicPeak == 0.0f,
          "Gate E9: dsplab_transport_panic must immediately zero output, peak=" + std::to_string(panicPeak));

    dsplab_transport_destroy(t);
  }
}

} // namespace

int main() {
  testSvfUnitImpulse();
  testBlockSizeInvariance();
  testPolyBlepBounds();
  testPathologicalFuzz();
  testCAbi();
  testSpscQueue();
  testOversampledSaturator();
  testZeroPhaseFiltFilt();
  testStftColaAndFreeze();
  testFixedModMatrix();
  testLadderFilter();
  testReleaseStageVoiceStealing();
  testSimdFloat4();
  testUnisonOscillator();
  testOversampler4x();
  testWdfDiodeClipper();
  testKarplusStrongString();
  testMpeNoteExpression();
  testAntiClickStealSustainPanicSeekFlush();
  testStereoFxSuiteAndCAbi();
  testSampleZoneEngineAndCAbi();
  testKaiserSincResampler();
  testTransientPhaseVocoder();
  testAuralMeasureAndStemEq();
  testWave6GlassBoxGatesE3ToE7();
  testWave7MusicalTransportAndGateE9();

  if (gFailures == 0) {
    std::cout << "[PASS] All dsp_core verification tests passed.\n";
    return EXIT_SUCCESS;
  }
  std::cerr << "[FAIL] " << gFailures << " check(s) failed.\n";
  return EXIT_FAILURE;
}
