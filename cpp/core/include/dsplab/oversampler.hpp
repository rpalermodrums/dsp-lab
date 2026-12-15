#pragma once

#include <cstddef>

#include "dsplab/rt_attributes.hpp"
#include "dsplab/svf.hpp"

namespace dsplab {

/// Reusable 2x or 4x oversampler for arbitrary nonlinear waveshapers.
/// Uses linear upsampling, applies the user-supplied nonlinear callable at Factor*fs,
/// filters with a TPT SVF anti-aliasing lowpass at 0.44*fs, and decimates back to fs.
template <size_t Factor>
class Oversampler {
  static_assert(Factor == 2 || Factor == 4, "Oversampler supports Factor = 2 or 4");

public:
  static constexpr size_t kFactor = Factor;

  void prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    aaFilter_.prepare(sampleRate_ * static_cast<double>(Factor));
    aaFilter_.setMode(SvfMode::Lowpass);
    aaFilter_.setParams(static_cast<float>(sampleRate_ * 0.44), 0.7071f);
    reset();
  }

  void reset() noexcept {
    aaFilter_.reset();
    prevInput_ = 0.0f;
  }

  [[nodiscard]] double oversampledRate() const noexcept {
    return sampleRate_ * static_cast<double>(Factor);
  }

  template <typename Fn>
  [[nodiscard]] float processSample(float x, Fn&& nonlinear) noexcept DSPLAB_NONBLOCKING {
    constexpr float kInvFactor = 1.0f / static_cast<float>(Factor);
    const float prev = prevInput_;
    const float delta = x - prev;
    prevInput_ = x;

    float acc = 0.0f;
    for (size_t k = 1; k <= Factor; ++k) {
      const float up = prev + delta * (static_cast<float>(k) * kInvFactor);
      const float shaped = nonlinear(up);
      acc += aaFilter_.processSample(shaped);
    }
    return acc * kInvFactor;
  }

private:
  double sampleRate_ = 48000.0;
  TptSvf aaFilter_;
  float prevInput_ = 0.0f;
};

} // namespace dsplab
