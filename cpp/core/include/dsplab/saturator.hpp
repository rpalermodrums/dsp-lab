#pragma once

#include <algorithm>
#include <cmath>

#include "dsplab/rt_attributes.hpp"
#include "dsplab/svf.hpp"

namespace dsplab {

/// 2x oversampled tanh saturator.
/// Upsamples with linear interpolation, applies tanh waveshaping at 2*fs,
/// lowpasses at 0.44*fs to reject foldback harmonics, and decimates back to fs.
class OversampledSaturator {
public:
  void prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    aaFilter_.prepare(sampleRate_ * 2.0);
    aaFilter_.setMode(SvfMode::Lowpass);
    aaFilter_.setParams(static_cast<float>(sampleRate_ * 0.44), 0.7071f);
    reset();
  }

  void reset() noexcept {
    aaFilter_.reset();
    prevInput_ = 0.0f;
  }

  [[nodiscard]] float processSample(float x, float drive) noexcept DSPLAB_NONBLOCKING {
    const float d = std::clamp(drive, 1.0f, 10.0f);
    const float norm = 1.0f / std::tanh(d);

    // 2x upsampled samples: midpoint + current sample
    const float mid = 0.5f * (prevInput_ + x);
    prevInput_ = x;

    const float s0 = aaFilter_.processSample(std::tanh(mid * d) * norm);
    const float s1 = aaFilter_.processSample(std::tanh(x * d) * norm);
    return 0.5f * (s0 + s1);
  }

private:
  double sampleRate_ = 48000.0;
  TptSvf aaFilter_;
  float prevInput_ = 0.0f;
};

} // namespace dsplab
