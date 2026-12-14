#pragma once

#include <cmath>

namespace dsplab {

/// One-pole exponential smoother for click-free per-sample parameter changes.
/// Avoids zipper noise when DAW automation or UI sliders update at block rate.
class OnePoleSmoother {
public:
  void prepare(double sampleRate, float smoothingTimeMs = 10.0f) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    setSmoothingTimeMs(smoothingTimeMs);
  }

  void setSmoothingTimeMs(float smoothingTimeMs) noexcept {
    if (smoothingTimeMs <= 0.0f) {
      alpha_ = 1.0f;
      return;
    }
    const double tauSamples = (static_cast<double>(smoothingTimeMs) * 0.001) * sampleRate_;
    alpha_ = static_cast<float>(1.0 - std::exp(-1.0 / tauSamples));
  }

  void reset(float initialValue) noexcept {
    current_ = initialValue;
    target_ = initialValue;
  }

  void setTarget(float target) noexcept { target_ = target; }

  [[nodiscard]] float next() noexcept {
    current_ += alpha_ * (target_ - current_);
    return current_;
  }

  [[nodiscard]] float current() const noexcept { return current_; }

private:
  double sampleRate_ = 48000.0;
  float alpha_ = 1.0f;
  float current_ = 0.0f;
  float target_ = 0.0f;
};

} // namespace dsplab
