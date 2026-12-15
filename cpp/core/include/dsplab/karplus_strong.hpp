#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "dsplab/delay.hpp"
#include "dsplab/rt_attributes.hpp"

namespace dsplab {

/// Physical modeling plucked string using the Karplus-Strong waveguide algorithm.
/// Uses a pre-allocated FractionalDelayLine, deterministic zero-mean noise-burst
/// excitation on pluck(), and a one-pole damping lowpass in the feedback loop.
/// Zero heap allocations after prepare().
class KarplusStrongString {
public:
  void prepare(double sampleRate, float minFreqHz = 20.0f) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    minFreqHz_ = std::clamp(minFreqHz, 10.0f, 1000.0f);
    const float maxDelaySec = (1.0f / minFreqHz_) + 0.01f;
    delay_.prepare(sampleRate_, maxDelaySec);
    reset();
  }

  void reset() noexcept {
    delay_.reset();
    lpState_ = 0.0f;
    rngState_ = kDefaultSeed;
  }

  void setDecay(float decay) noexcept {
    feedbackGain_ = std::clamp(decay, 0.5f, 0.9999f);
  }

  void setDamping(float damping) noexcept {
    damping_ = std::clamp(damping, 0.0f, 0.9f);
  }

  /// Excites the string at freqHz with a deterministic zero-mean noise burst scaled by velocity.
  /// Zero allocations; safe to call on the audio thread after prepare().
  void pluck(float freqHz, float velocity) noexcept {
    const float clampedFreq = std::clamp(freqHz, minFreqHz_, static_cast<float>(sampleRate_ * 0.45));
    const float clampedVel = std::clamp(velocity, 0.0f, 1.0f);

    const float period = static_cast<float>(sampleRate_) / clampedFreq;
    // Compensate for 1-sample loop latency plus one-pole lowpass group delay d / (1 - d).
    const float filterDelay = damping_ / (1.0f - damping_);
    delaySamples_ = std::max(1.0f, period - 1.0f - filterDelay);

    delay_.reset();
    lpState_ = 0.0f;

    const size_t burstLen = std::max<size_t>(2, static_cast<size_t>(std::ceil(period)));
    const uint32_t seedSnapshot = rngState_;

    // First pass: compute mean for zero-DC excitation without allocating a scratch buffer.
    uint32_t s = seedSnapshot;
    float sum = 0.0f;
    for (size_t i = 0; i < burstLen; ++i) {
      sum += nextNoise(s);
    }
    const float mean = sum / static_cast<float>(burstLen);

    // Second pass: push DC-removed noise burst into the pre-allocated delay line.
    s = seedSnapshot;
    for (size_t i = 0; i < burstLen; ++i) {
      const float sample = (nextNoise(s) - mean) * clampedVel;
      delay_.push(sample);
    }
    rngState_ = s;
  }

  [[nodiscard]] float processSample() noexcept DSPLAB_NONBLOCKING {
    const float delayed = delay_.readSamples(delaySamples_);
    const float filtered = (1.0f - damping_) * delayed + damping_ * lpState_;
    lpState_ = flushDenormal(filtered);
    const float fedBack = flushDenormal(lpState_ * feedbackGain_);
    delay_.push(fedBack);
    return delayed;
  }

private:
  static constexpr uint32_t kDefaultSeed = 0x12345678u;

  static float nextNoise(uint32_t& state) noexcept {
    // Deterministic xorshift32 mapped to [-1.0, +1.0]
    uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return (static_cast<float>(x) * (2.0f / 4294967295.0f)) - 1.0f;
  }

  static float flushDenormal(float x) noexcept {
    return (std::fabs(x) < 1.0e-20f) ? 0.0f : x;
  }

  double sampleRate_ = 48000.0;
  float minFreqHz_ = 20.0f;
  float delaySamples_ = 100.0f;
  float feedbackGain_ = 0.996f;
  float damping_ = 0.5f;
  float lpState_ = 0.0f;
  uint32_t rngState_ = kDefaultSeed;

  FractionalDelayLine delay_;
};

} // namespace dsplab
