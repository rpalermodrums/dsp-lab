#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

#include "dsplab/rt_attributes.hpp"

namespace dsplab {

/// Stereo quadrature-LFO fractional-delay chorus.
/// Pre-allocates circular delay buffers in prepare(); process() is zero-allocation & nonblocking.
class StereoChorus {
public:
  void prepare(double sampleRate, size_t /*maxBlockSize*/ = 512) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    const size_t minSamples = static_cast<size_t>(std::ceil(sampleRate_ * 0.060)) + 8; // up to 60 ms
    size_t cap = 1;
    while (cap < minSamples) cap <<= 1;

    bufStorageL_.assign(cap, 0.0f);
    bufStorageR_.assign(cap, 0.0f);
    ptrL_ = bufStorageL_.data();
    ptrR_ = bufStorageR_.data();
    cap_ = cap;
    mask_ = cap - 1;
    writePos_ = 0;

    setRateHz(rateHz_);
    reset();
  }

  void reset() noexcept DSPLAB_NONBLOCKING {
    for (size_t i = 0; i < cap_; ++i) {
      ptrL_[i] = 0.0f;
      ptrR_[i] = 0.0f;
    }
    writePos_ = 0;
    phase_ = 0.0;
  }

  void setRateHz(float hz) noexcept DSPLAB_NONBLOCKING {
    rateHz_ = std::clamp(hz, 0.05f, 10.0f);
    phaseInc_ = static_cast<double>(rateHz_) / sampleRate_;
  }

  void setDepthMs(float ms) noexcept DSPLAB_NONBLOCKING {
    depthMs_ = std::clamp(ms, 0.1f, 12.0f);
  }

  void setBaseDelayMs(float ms) noexcept DSPLAB_NONBLOCKING {
    baseDelayMs_ = std::clamp(ms, 2.0f, 30.0f);
  }

  void setFeedback(float fb) noexcept DSPLAB_NONBLOCKING {
    feedback_ = std::clamp(fb, -0.7f, 0.7f);
  }

  void setMix(float mix) noexcept DSPLAB_NONBLOCKING {
    mix_ = std::clamp(mix, 0.0f, 1.0f);
  }

  [[nodiscard]] float mix() const noexcept DSPLAB_NONBLOCKING { return mix_; }

  void processSample(float inL, float inR, float& outL, float& outR) noexcept DSPLAB_NONBLOCKING {
    if (cap_ < 4) {
      outL = inL;
      outR = inR;
      return;
    }

    // Quadrature LFO (90-degree stereo phase offset)
    const double angle = kTwoPi * phase_;
    const float lfoL = static_cast<float>(std::sin(angle));
    const float lfoR = static_cast<float>(std::cos(angle));
    phase_ += phaseInc_;
    if (phase_ >= 1.0) phase_ -= 1.0;

    const float sr = static_cast<float>(sampleRate_);
    const float delaySamplesL = (baseDelayMs_ + depthMs_ * lfoL) * 0.001f * sr;
    const float delaySamplesR = (baseDelayMs_ + depthMs_ * lfoR) * 0.001f * sr;

    const float wetL = readInterpolated(ptrL_, delaySamplesL);
    const float wetR = readInterpolated(ptrR_, delaySamplesR);

    ptrL_[writePos_] = flushDenormal(inL + wetL * feedback_);
    ptrR_[writePos_] = flushDenormal(inR + wetR * feedback_);
    writePos_ = (writePos_ + 1) & mask_;

    outL = inL * (1.0f - mix_) + wetL * mix_;
    outR = inR * (1.0f - mix_) + wetR * mix_;
  }

  void process(const float* inL, const float* inR, float* outL, float* outR,
               size_t numFrames) noexcept DSPLAB_NONBLOCKING {
    for (size_t i = 0; i < numFrames; ++i) {
      float yL = 0.0f;
      float yR = 0.0f;
      processSample(inL[i], inR[i], yL, yR);
      outL[i] = yL;
      outR[i] = yR;
    }
  }

private:
  static constexpr double kTwoPi = 6.283185307179586476925286766559;

  static float flushDenormal(float x) noexcept DSPLAB_NONBLOCKING {
    return (std::fabs(x) < 1.0e-20f) ? 0.0f : x;
  }

  [[nodiscard]] float readInterpolated(const float* buf, float delaySamples) const noexcept DSPLAB_NONBLOCKING {
    const float maxDelay = static_cast<float>(cap_ - 3);
    const float clamped = std::clamp(delaySamples, 1.0f, maxDelay);
    const float readPos = static_cast<float>(writePos_) - clamped;
    const float floorPos = std::floor(readPos);
    const float frac = readPos - floorPos;

    const size_t idx0 = static_cast<size_t>(static_cast<ptrdiff_t>(floorPos)) & mask_;
    const size_t idx1 = (idx0 + 1) & mask_;
    return buf[idx0] + frac * (buf[idx1] - buf[idx0]);
  }

  double sampleRate_ = 48000.0;
  float rateHz_ = 0.85f;
  float depthMs_ = 3.2f;
  float baseDelayMs_ = 11.5f;
  float feedback_ = 0.15f;
  float mix_ = 0.20f;

  double phase_ = 0.0;
  double phaseInc_ = 0.85 / 48000.0;

  std::vector<float> bufStorageL_;
  std::vector<float> bufStorageR_;
  float* ptrL_ = nullptr;
  float* ptrR_ = nullptr;
  size_t cap_ = 0;
  size_t mask_ = 0;
  size_t writePos_ = 0;
};

/// Stereo 4-stage first-order allpass cascade phaser with LFO sweep.
/// Completely stack/member allocated; zero heap usage at any point.
class StereoPhaser {
public:
  static constexpr size_t kNumStages = 4;

  void prepare(double sampleRate, size_t /*maxBlockSize*/ = 512) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    setRateHz(rateHz_);
    reset();
  }

  void reset() noexcept DSPLAB_NONBLOCKING {
    for (size_t s = 0; s < kNumStages; ++s) {
      stateL_[s] = 0.0f;
      stateR_[s] = 0.0f;
    }
    fbL_ = 0.0f;
    fbR_ = 0.0f;
    phase_ = 0.0;
  }

  void setRateHz(float hz) noexcept DSPLAB_NONBLOCKING {
    rateHz_ = std::clamp(hz, 0.05f, 10.0f);
    phaseInc_ = static_cast<double>(rateHz_) / sampleRate_;
  }

  void setDepth(float depth) noexcept DSPLAB_NONBLOCKING {
    depth_ = std::clamp(depth, 0.0f, 1.0f);
  }

  void setFeedback(float fb) noexcept DSPLAB_NONBLOCKING {
    feedback_ = std::clamp(fb, -0.85f, 0.85f);
  }

  void setMix(float mix) noexcept DSPLAB_NONBLOCKING {
    mix_ = std::clamp(mix, 0.0f, 1.0f);
  }

  [[nodiscard]] float mix() const noexcept DSPLAB_NONBLOCKING { return mix_; }

  void processSample(float inL, float inR, float& outL, float& outR) noexcept DSPLAB_NONBLOCKING {
    const double angle = kTwoPi * phase_;
    const float modL = 0.5f + 0.5f * static_cast<float>(std::sin(angle)) * depth_;
    const float modR = 0.5f + 0.5f * static_cast<float>(std::cos(angle)) * depth_;
    phase_ += phaseInc_;
    if (phase_ >= 1.0) phase_ -= 1.0;

    // Exponential frequency sweep across [300 Hz, 2400 Hz] (3 octaves)
    const float maxFreq = static_cast<float>(sampleRate_ * 0.42);
    const float freqL = std::clamp(300.0f * std::exp2(modL * 3.0f), 40.0f, maxFreq);
    const float freqR = std::clamp(300.0f * std::exp2(modR * 3.0f), 40.0f, maxFreq);

    const float gL = std::tan(kPi * freqL / static_cast<float>(sampleRate_));
    const float gR = std::tan(kPi * freqR / static_cast<float>(sampleRate_));
    const float aL = (gL - 1.0f) / (gL + 1.0f);
    const float aR = (gR - 1.0f) / (gR + 1.0f);

    float xL = inL + fbL_ * feedback_;
    float xR = inR + fbR_ * feedback_;
    for (size_t s = 0; s < kNumStages; ++s) {
      const float yL = aL * xL + stateL_[s];
      stateL_[s] = flushDenormal(xL - aL * yL);
      xL = yL;

      const float yR = aR * xR + stateR_[s];
      stateR_[s] = flushDenormal(xR - aR * yR);
      xR = yR;
    }
    fbL_ = flushDenormal(xL);
    fbR_ = flushDenormal(xR);

    // Classic phaser notch summing: mix=0 -> pure dry, mix=1 -> 50/50 dry+allpass deep notches
    const float wetWeight = 0.5f * mix_;
    const float dryWeight = 1.0f - wetWeight;
    outL = inL * dryWeight + xL * wetWeight;
    outR = inR * dryWeight + xR * wetWeight;
  }

  void process(const float* inL, const float* inR, float* outL, float* outR,
               size_t numFrames) noexcept DSPLAB_NONBLOCKING {
    for (size_t i = 0; i < numFrames; ++i) {
      float yL = 0.0f;
      float yR = 0.0f;
      processSample(inL[i], inR[i], yL, yR);
      outL[i] = yL;
      outR[i] = yR;
    }
  }

private:
  static constexpr float kPi = 3.14159265358979323846f;
  static constexpr double kTwoPi = 6.283185307179586476925286766559;

  static float flushDenormal(float x) noexcept DSPLAB_NONBLOCKING {
    return (std::fabs(x) < 1.0e-20f) ? 0.0f : x;
  }

  double sampleRate_ = 48000.0;
  float rateHz_ = 0.45f;
  float depth_ = 0.85f;
  float feedback_ = 0.35f;
  float mix_ = 0.15f;

  double phase_ = 0.0;
  double phaseInc_ = 0.45 / 48000.0;

  std::array<float, kNumStages> stateL_{};
  std::array<float, kNumStages> stateR_{};
  float fbL_ = 0.0f;
  float fbR_ = 0.0f;
};

} // namespace dsplab
