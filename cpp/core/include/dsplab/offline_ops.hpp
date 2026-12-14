#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include "dsplab/svf.hpp"

namespace dsplab {

/// Non-causal zero-phase forward-backward IIR filter ("filtfilt").
/// Only possible offline: filters forward, reverses, filters again, reverses back.
/// Cancels all phase distortion (symmetric impulse response) and doubles rolloff slope.
inline void zeroPhaseFiltFilt(std::vector<float>& signal, double sampleRate,
                              float cutoffHz, float q, SvfMode mode = SvfMode::Lowpass) {
  if (signal.empty()) return;

  TptSvf filter;
  filter.prepare(sampleRate);
  filter.setMode(mode);
  filter.setParams(cutoffHz, q);

  // Forward pass
  for (float& s : signal) {
    s = filter.processSample(s);
  }

  // Backward pass
  filter.reset();
  for (size_t i = signal.size(); i-- > 0;) {
    signal[i] = filter.processSample(signal[i]);
  }
}

/// 2-pass offline stereo peak normalization (requires full-file lookahead).
/// Returns the applied linear gain factor.
inline float normalizeStereoPeak(std::vector<float>& left, std::vector<float>& right,
                                 float targetPeakDb = -1.0f) {
  float peak = 0.0f;
  for (float s : left) peak = std::max(peak, std::fabs(s));
  for (float s : right) peak = std::max(peak, std::fabs(s));
  if (peak <= 1e-9f) return 1.0f;

  const float targetLinear = std::pow(10.0f, targetPeakDb / 20.0f);
  const float gain = targetLinear / peak;
  for (float& s : left) s *= gain;
  for (float& s : right) s *= gain;
  return gain;
}

} // namespace dsplab
