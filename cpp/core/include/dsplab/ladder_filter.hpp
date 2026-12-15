#pragma once

#include <algorithm>
#include <cmath>

#include "dsplab/rt_attributes.hpp"

namespace dsplab {

/// 4-pole (24 dB/oct) nonlinear Zero-Delay Feedback Moog-style transistor ladder filter.
/// Uses Mystran's cheap-nonlinear pivotal tanh secant linearization across all 4 stages
/// for unconditionally stable, denormal-safe filtering and bounded self-oscillation.
class LadderFilter {
public:
  void prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    updateCoefficients();
  }

  void reset() noexcept {
    s1_ = 0.0f;
    s2_ = 0.0f;
    s3_ = 0.0f;
    s4_ = 0.0f;
  }

  /// Sets filter cutoff in Hz and normalized resonance in [0.0, 1.0].
  /// Resonance near 1.0 drives bounded self-oscillation (feedback k up to 4.2).
  void setParams(float cutoffHz, float resonance) noexcept {
    cutoffHz_ = std::clamp(cutoffHz, 20.0f, static_cast<float>(sampleRate_ * 0.45));
    resonance_ = std::clamp(resonance, 0.0f, 1.0f);
    updateCoefficients();
  }

  [[nodiscard]] float processSample(float x) noexcept DSPLAB_NONBLOCKING {
    // Mystran pivotal secant gains t(v) = tanh(v) / v
    const float t0 = tanhSecant(x - k_ * s4_);
    const float t1 = tanhSecant(s1_);
    const float t2 = tanhSecant(s2_);
    const float t3 = tanhSecant(s3_);
    const float t4 = tanhSecant(s4_);

    // Per-stage TPT integrator gains
    const float g1 = 1.0f / (1.0f + g_ * t1);
    const float g2 = 1.0f / (1.0f + g_ * t2);
    const float g3 = 1.0f / (1.0f + g_ * t3);
    const float g4 = 1.0f / (1.0f + g_ * t4);

    // Zero-delay feedback solution: y4 = S + G * (x - k * y4)
    const float c1 = g1 * g_ * t0;
    const float c2 = g2 * g_ * t1 * c1;
    const float c3 = g3 * g_ * t2 * c2;
    const float G  = g4 * g_ * t3 * c3;

    const float y1_0 = g1 * s1_;
    const float y2_0 = g2 * (s2_ + g_ * t1 * y1_0);
    const float y3_0 = g3 * (s3_ + g_ * t2 * y2_0);
    const float S    = g4 * (s4_ + g_ * t3 * y3_0);

    const float u  = (x - k_ * S) / (1.0f + k_ * G);

    // Evaluate all 4 stages with resolved ZDF input u
    const float y1 = g1 * (s1_ + g_ * t0 * u);
    const float y2 = g2 * (s2_ + g_ * t1 * y1);
    const float y3 = g3 * (s3_ + g_ * t2 * y2);
    const float y4 = g4 * (s4_ + g_ * t3 * y3);

    // Trapezoidal state updates with denormal flushing
    s1_ = flushDenormal(2.0f * y1 - s1_);
    s2_ = flushDenormal(2.0f * y2 - s2_);
    s3_ = flushDenormal(2.0f * y3 - s3_);
    s4_ = flushDenormal(2.0f * y4 - s4_);

    return y4;
  }

private:
  static constexpr float kPi = 3.14159265358979323846f;

  static float tanhSecant(float x) noexcept {
    const float ax = std::fabs(x);
    if (ax < 1.0e-4f) {
      return 1.0f - (x * x) * (1.0f / 3.0f);
    }
    return std::tanh(x) / x;
  }

  static float flushDenormal(float x) noexcept {
    return (std::fabs(x) < 1.0e-20f) ? 0.0f : x;
  }

  void updateCoefficients() noexcept {
    g_ = std::tan(kPi * cutoffHz_ / static_cast<float>(sampleRate_));
    k_ = resonance_ * 4.2f;
  }

  double sampleRate_ = 48000.0;
  float cutoffHz_ = 1200.0f;
  float resonance_ = 0.0f;
  float g_ = 0.0787f;
  float k_ = 0.0f;

  float s1_ = 0.0f;
  float s2_ = 0.0f;
  float s3_ = 0.0f;
  float s4_ = 0.0f;
};

} // namespace dsplab
