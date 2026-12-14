#pragma once

#include <algorithm>
#include <cmath>

namespace dsplab {

/// Smooth sine LFO for modulating filter cutoff or pitch.
class SineLfo {
public:
  void prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    updateInc();
  }

  void reset(double phase = 0.0) noexcept {
    phase_ = phase - std::floor(phase);
  }

  void setRateHz(float hz) noexcept {
    rateHz_ = std::clamp(hz, 0.05f, 25.0f);
    updateInc();
  }

  [[nodiscard]] float next() noexcept {
    const float out = static_cast<float>(std::sin(kTwoPi * phase_));
    phase_ += phaseInc_;
    if (phase_ >= 1.0) phase_ -= 1.0;
    return out;
  }

private:
  static constexpr double kTwoPi = 6.283185307179586476925286766559;

  void updateInc() noexcept { phaseInc_ = static_cast<double>(rateHz_) / sampleRate_; }

  double sampleRate_ = 48000.0;
  float rateHz_ = 1.5f;
  double phase_ = 0.0;
  double phaseInc_ = 1.5 / 48000.0;
};

} // namespace dsplab
