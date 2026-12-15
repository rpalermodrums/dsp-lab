#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "dsplab/c_api.h"
#include "dsplab/ladder_filter.hpp"
#include "dsplab/mod_matrix.hpp"
#include "dsplab/offline_ops.hpp"
#include "dsplab/oscillator.hpp"
#include "dsplab/poly_synth.hpp"
#include "dsplab/saturator.hpp"
#include "dsplab/simd.hpp"
#include "dsplab/spsc_queue.hpp"
#include "dsplab/stft.hpp"
#include "dsplab/svf.hpp"
#include "dsplab/unison_osc.hpp"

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

  if (gFailures == 0) {
    std::cout << "[PASS] All dsp_core verification tests passed.\n";
    return EXIT_SUCCESS;
  }
  std::cerr << "[FAIL] " << gFailures << " check(s) failed.\n";
  return EXIT_FAILURE;
}
