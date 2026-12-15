#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "dsplab/rt_attributes.hpp"

namespace dsplab {

enum class SvfMode : uint8_t {
  Lowpass = 0,
  Highpass = 1,
  Bandpass = 2,
  Notch = 3
};

/// Topology-Preserving Transform State Variable Filter (Cytomic / Andrew Simper).
/// Unconditionally stable under fast cutoff/resonance modulation.
class TptSvf {
public:
  void prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    updateCoefficients();
  }

  void reset() noexcept {
    ic1eq_ = 0.0f;
    ic2eq_ = 0.0f;
  }

  void setMode(SvfMode mode) noexcept { mode_ = mode; }

  void setParams(float cutoffHz, float resonanceQ) noexcept {
    cutoffHz_ = std::clamp(cutoffHz, 20.0f, static_cast<float>(sampleRate_ * 0.48));
    q_ = std::clamp(resonanceQ, 0.5f, 18.0f);
    updateCoefficients();
  }

  [[nodiscard]] float processSample(float v0) noexcept DSPLAB_NONBLOCKING {
    const float v3 = v0 - ic2eq_;
    const float v1 = a1_ * ic1eq_ + a2_ * v3;
    const float v2 = ic2eq_ + a2_ * ic1eq_ + a3_ * v3;

    ic1eq_ = flushDenormal(2.0f * v1 - ic1eq_);
    ic2eq_ = flushDenormal(2.0f * v2 - ic2eq_);

    switch (mode_) {
      case SvfMode::Lowpass:  return v2;
      case SvfMode::Bandpass: return v1;
      case SvfMode::Highpass: return v0 - k_ * v1 - v2;
      case SvfMode::Notch:    return v0 - k_ * v1;
    }
    return v2;
  }

private:
  static constexpr float kPi = 3.14159265358979323846f;

  static float flushDenormal(float x) noexcept {
    return (std::fabs(x) < 1.0e-20f) ? 0.0f : x;
  }

  void updateCoefficients() noexcept {
    const float g = std::tan(kPi * cutoffHz_ / static_cast<float>(sampleRate_));
    k_ = 1.0f / q_;
    a1_ = 1.0f / (1.0f + g * (g + k_));
    a2_ = g * a1_;
    a3_ = g * a2_;
  }

  double sampleRate_ = 48000.0;
  float cutoffHz_ = 1200.0f;
  float q_ = 0.7071f;
  SvfMode mode_ = SvfMode::Lowpass;

  float k_ = 1.4142f;
  float a1_ = 0.0f;
  float a2_ = 0.0f;
  float a3_ = 0.0f;
  float ic1eq_ = 0.0f;
  float ic2eq_ = 0.0f;
};

} // namespace dsplab
