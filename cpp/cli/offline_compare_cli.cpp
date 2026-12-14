#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <vector>

#include "dsplab/offline_ops.hpp"
#include "dsplab/poly_synth.hpp"
#include "dsplab/svf.hpp"

int main() {
  constexpr double kSr = 48000.0;

  std::cout << "=== Phase 2: Real-Time vs. Offline DSP Tradeoffs Lab ===\n\n";

  // 1. Causal Real-Time SVF vs. Non-Causal Offline Zero-Phase filtfilt
  constexpr size_t kN = 1024;
  constexpr size_t kMid = kN / 2;
  std::vector<float> causalIr(kN, 0.0f);
  std::vector<float> zeroPhaseIr(kN, 0.0f);
  causalIr[kMid] = 1.0f;
  zeroPhaseIr[kMid] = 1.0f;

  dsplab::TptSvf svf;
  svf.prepare(kSr);
  svf.setMode(dsplab::SvfMode::Lowpass);
  svf.setParams(1200.0f, 1.2f);
  for (float& s : causalIr) s = svf.processSample(s);

  dsplab::zeroPhaseFiltFilt(zeroPhaseIr, kSr, 1200.0f, 1.2f, dsplab::SvfMode::Lowpass);

  float causalPreEnergy = 0.0f;
  float zpPreEnergy = 0.0f;
  float zpSymmetryErr = 0.0f;
  for (size_t k = 1; k < 128; ++k) {
    causalPreEnergy += causalIr[kMid - k] * causalIr[kMid - k];
    zpPreEnergy += zeroPhaseIr[kMid - k] * zeroPhaseIr[kMid - k];
    zpSymmetryErr = std::max(zpSymmetryErr, std::fabs(zeroPhaseIr[kMid - k] - zeroPhaseIr[kMid + k]));
  }

  std::cout << "[1] Filter Causality & Phase Response (1200 Hz LP, Q=1.2)\n"
            << "    Causal RT TPT-SVF    : pre-ringing energy = " << causalPreEnergy
            << " (strictly causal, 0 samples latency, minimum-phase lag)\n"
            << "    Offline filtfilt     : pre-ringing energy = " << std::fixed << std::setprecision(6)
            << zpPreEnergy << " | symmetry error = " << zpSymmetryErr
            << " (exact zero-phase, requires full-buffer lookahead)\n\n";

  // 2. Offline Throughput Benchmark + 2-Pass Peak Normalization
  constexpr double kRenderSeconds = 30.0;
  constexpr size_t kTotalFrames = static_cast<size_t>(kSr * kRenderSeconds);
  constexpr size_t kBlock = 512;

  dsplab::PolySynth synth;
  synth.prepare(kSr, kBlock);
  for (int note : {48, 52, 55, 59, 62, 67, 71, 76}) {
    synth.noteOn(note, 0.7f); // all 8 voices active
  }

  std::vector<float> outL(kTotalFrames);
  std::vector<float> outR(kTotalFrames);

  const auto t0 = std::chrono::steady_clock::now();
  for (size_t pos = 0; pos < kTotalFrames; pos += kBlock) {
    const size_t n = std::min(kBlock, kTotalFrames - pos);
    synth.process(outL.data() + pos, outR.data() + pos, n);
  }
  const auto t1 = std::chrono::steady_clock::now();

  const double elapsedMs =
      std::chrono::duration<double, std::milli>(t1 - t0).count();
  const double speedup = (kRenderSeconds * 1000.0) / elapsedMs;
  const double est128BudgetLoadPct = (100.0 / speedup);

  const float normGain = dsplab::normalizeStereoPeak(outL, outR, -1.0f);

  std::cout << "[2] 8-Voice PolySynth Offline Throughput (30.0s @ 48 kHz)\n"
            << "    Elapsed time         : " << std::setprecision(2) << elapsedMs << " ms\n"
            << "    Offline speedup      : " << speedup << "x real-time\n"
            << "    Est. RT CPU load     : " << est128BudgetLoadPct
            << "% of a 128-sample (2.67 ms) real-time callback budget\n"
            << "    2-Pass Normalization : applied " << std::setprecision(3) << normGain
            << "x linear gain to hit -1.0 dBFS peak (offline-only lookahead)\n";

  return 0;
}
