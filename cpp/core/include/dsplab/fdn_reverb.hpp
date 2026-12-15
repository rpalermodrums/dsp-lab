#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

#include "dsplab/rt_attributes.hpp"

namespace dsplab {

/// 8x8 Householder Feedback Delay Network stereo reverb:
/// - Orthogonal scattering matrix H = I - (2/8) * 1 * 1^T
/// - 8 mutually prime pre-allocated delay lines scaled from 48 kHz
/// - Per-line one-pole high-frequency damping + RT60-proportional feedback gains (0..0.96)
/// - Pre-allocated stereo pre-delay and Mid/Side stereo spread control
/// Zero allocations and zero locks inside process() / processSample().
class FdnReverb8 {
public:
  static constexpr size_t kNumLines = 8;

  void prepare(double sampleRate, size_t /*maxBlockSize*/ = 512) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    const double scale = sampleRate_ / 48000.0;

    static constexpr std::array<size_t, kNumLines> kBasePrimes48k = {
        1117, 1361, 1607, 1949, 2293, 2699, 3181, 3779};

    double sumDelays = 0.0;
    for (size_t c = 0; c < kNumLines; ++c) {
      size_t target = std::max<size_t>(
          17, static_cast<size_t>(std::lround(static_cast<double>(kBasePrimes48k[c]) * scale)));
      target = nextPrimeAboveOrEqual(target);
      // Guarantee strict distinct primes even at extreme low sample rates
      while (c > 0 && target <= delayLen_[c - 1]) {
        target = nextPrimeAboveOrEqual(delayLen_[c - 1] + 2);
      }
      delayLen_[c] = target;
      sumDelays += static_cast<double>(target);

      size_t cap = 1;
      while (cap < target + 4) cap <<= 1;
      lineStorage_[c].assign(cap, 0.0f);
      linePtr_[c] = lineStorage_[c].data();
      lineCap_[c] = cap;
      lineMask_[c] = cap - 1;
      writePos_[c] = 0;
    }
    meanDelaySamples_ = static_cast<float>(sumDelays / static_cast<double>(kNumLines));

    // Pre-allocate stereo pre-delay up to 200 ms
    const size_t maxPreSamples = static_cast<size_t>(std::ceil(sampleRate_ * 0.20)) + 8;
    size_t preCap = 1;
    while (preCap < maxPreSamples) preCap <<= 1;
    preDelayStorageL_.assign(preCap, 0.0f);
    preDelayStorageR_.assign(preCap, 0.0f);
    prePtrL_ = preDelayStorageL_.data();
    prePtrR_ = preDelayStorageR_.data();
    preCap_ = preCap;
    preMask_ = preCap - 1;
    preWritePos_ = 0;

    setPreDelayMs(preDelayMs_);
    setDecay(decay_);
    setDamping(damping_);
    reset();
  }

  void reset() noexcept DSPLAB_NONBLOCKING {
    for (size_t c = 0; c < kNumLines; ++c) {
      float* p = linePtr_[c];
      const size_t cap = lineCap_[c];
      for (size_t i = 0; i < cap; ++i) p[i] = 0.0f;
      writePos_[c] = 0;
      dampState_[c] = 0.0f;
    }
    for (size_t i = 0; i < preCap_; ++i) {
      prePtrL_[i] = 0.0f;
      prePtrR_[i] = 0.0f;
    }
    preWritePos_ = 0;
  }

  void setMix(float mix) noexcept DSPLAB_NONBLOCKING {
    mix_ = std::clamp(mix, 0.0f, 1.0f);
  }

  /// Sets normalized feedback decay gain in [0.0, 0.96] with per-line length normalization
  /// so all 8 delay lines decay with a uniform RT60 envelope.
  void setDecay(float feedbackGain) noexcept DSPLAB_NONBLOCKING {
    decay_ = std::clamp(feedbackGain, 0.0f, 0.96f);
    if (decay_ <= 1.0e-5f || meanDelaySamples_ <= 1.0f) {
      for (size_t c = 0; c < kNumLines; ++c) lineGain_[c] = 0.0f;
      return;
    }
    for (size_t c = 0; c < kNumLines; ++c) {
      const float ratio = static_cast<float>(delayLen_[c]) / meanDelaySamples_;
      lineGain_[c] = std::clamp(std::pow(decay_, ratio), 0.0f, 0.965f);
    }
  }

  /// Sets decay directly from desired RT60 reverberation time in seconds.
  void setRt60(float rt60Seconds) noexcept DSPLAB_NONBLOCKING {
    const float clampedRt60 = std::clamp(rt60Seconds, 0.05f, 20.0f);
    const float meanSec = meanDelaySamples_ / static_cast<float>(sampleRate_);
    const float refGain = std::clamp(std::pow(10.0f, -3.0f * meanSec / clampedRt60), 0.0f, 0.96f);
    setDecay(refGain);
  }

  /// Sets one-pole high-frequency damping coefficient in [0.0, 0.95].
  void setDamping(float damping) noexcept DSPLAB_NONBLOCKING {
    damping_ = std::clamp(damping, 0.0f, 0.95f);
  }

  void setPreDelayMs(float ms) noexcept DSPLAB_NONBLOCKING {
    preDelayMs_ = std::clamp(ms, 0.0f, 180.0f);
    const size_t maxAllowed = (preCap_ > 2) ? (preCap_ - 2) : 0;
    const size_t samples = static_cast<size_t>(std::lround((static_cast<double>(preDelayMs_) * 0.001) * sampleRate_));
    preDelaySamples_ = std::min(samples, maxAllowed);
  }

  void setStereoSpread(float spread) noexcept DSPLAB_NONBLOCKING {
    stereoSpread_ = std::clamp(spread, 0.0f, 1.0f);
  }

  [[nodiscard]] float mix() const noexcept DSPLAB_NONBLOCKING { return mix_; }
  [[nodiscard]] float decay() const noexcept DSPLAB_NONBLOCKING { return decay_; }
  [[nodiscard]] float damping() const noexcept DSPLAB_NONBLOCKING { return damping_; }

  [[nodiscard]] size_t tailSamples() const noexcept DSPLAB_NONBLOCKING {
    if (mix_ <= 1.0e-5f || decay_ <= 1.0e-4f) return 0;
    const double lnDecay = std::log(static_cast<double>(std::min(decay_, 0.96f)));
    if (lnDecay >= -1.0e-6) return static_cast<size_t>(sampleRate_ * 10.0);
    // -60 dB = ln(10^-3) = -6.90775527898
    const double rt60Samples = (-6.90775527898 / lnDecay) * static_cast<double>(meanDelaySamples_);
    const double bounded = std::clamp(rt60Samples, 0.0, sampleRate_ * 15.0);
    return preDelaySamples_ + static_cast<size_t>(bounded);
  }

  void processSample(float inL, float inR, float& outL, float& outR) noexcept DSPLAB_NONBLOCKING {
    if (preCap_ == 0) {
      outL = inL;
      outR = inR;
      return;
    }

    // 1. Pre-delay write & read
    prePtrL_[preWritePos_] = inL;
    prePtrR_[preWritePos_] = inR;
    const size_t preReadPos = (preWritePos_ + preCap_ - preDelaySamples_) & preMask_;
    const float preL = prePtrL_[preReadPos];
    const float preR = prePtrR_[preReadPos];
    preWritePos_ = (preWritePos_ + 1) & preMask_;

    // 2. Read each prime delay line and apply per-line one-pole HF damping + decay gain
    std::array<float, kNumLines> damped{};
    const float oneMinusDamp = 1.0f - damping_;
    for (size_t c = 0; c < kNumLines; ++c) {
      const size_t rIdx = (writePos_[c] + lineCap_[c] - delayLen_[c]) & lineMask_[c];
      const float delayed = linePtr_[c][rIdx];
      const float lp = flushDenormal(oneMinusDamp * delayed + damping_ * dampState_[c]);
      dampState_[c] = lp;
      damped[c] = lp * lineGain_[c];
    }

    // 3. 8x8 Householder orthogonal scattering: H * d = d - (2/8) * (1^T d) * 1
    const float sum = (damped[0] + damped[1] + damped[2] + damped[3]) +
                      (damped[4] + damped[5] + damped[6] + damped[7]);
    const float householderTerm = 0.25f * sum;

    // Decorrelated non-zero-sum stereo injection across all 8 modes (calibrated for passive wet headroom)
    constexpr float kInGain = 0.20f;
    const std::array<float, kNumLines> inject = {
        preL * kInGain,
        preR * kInGain,
        (0.8f * preL + 0.2f * preR) * kInGain,
        (0.8f * preR + 0.2f * preL) * kInGain,
        (0.6f * preL - 0.35f * preR) * kInGain,
        (0.6f * preR - 0.35f * preL) * kInGain,
        (0.5f * preL + 0.5f * preR) * kInGain,
        (0.5f * (preL - preR)) * kInGain};

    for (size_t c = 0; c < kNumLines; ++c) {
      const float fbSample = flushDenormal((damped[c] - householderTerm) + inject[c]);
      linePtr_[c][writePos_[c]] = fbSample;
      writePos_[c] = (writePos_[c] + 1) & lineMask_[c];
    }

    // 4. Decorrelated stereo output taps + Mid/Side stereo spread
    const float wetRawL = (damped[0] - damped[2] + damped[4] - damped[6]) * 0.45f;
    const float wetRawR = (damped[1] - damped[3] + damped[5] - damped[7]) * 0.45f;

    const float mid = 0.5f * (wetRawL + wetRawR);
    const float side = 0.5f * (wetRawL - wetRawR) * stereoSpread_;
    const float wetL = mid + side;
    const float wetR = mid - side;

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
  static float flushDenormal(float x) noexcept DSPLAB_NONBLOCKING {
    return (std::fabs(x) < 1.0e-20f) ? 0.0f : x;
  }

  static bool isPrime(size_t n) noexcept {
    if (n < 2) return false;
    if (n == 2 || n == 3) return true;
    if ((n % 2 == 0) || (n % 3 == 0)) return false;
    for (size_t d = 5; d * d <= n; d += 6) {
      if ((n % d == 0) || (n % (d + 2) == 0)) return false;
    }
    return true;
  }

  static size_t nextPrimeAboveOrEqual(size_t n) noexcept {
    if (n <= 2) return 2;
    size_t candidate = (n % 2 == 0) ? (n + 1) : n;
    while (!isPrime(candidate)) {
      candidate += 2;
    }
    return candidate;
  }

  double sampleRate_ = 48000.0;
  float meanDelaySamples_ = 2248.0f;
  float mix_ = 0.28f;
  float decay_ = 0.82f;
  float damping_ = 0.35f;
  float preDelayMs_ = 10.0f;
  float stereoSpread_ = 1.0f;

  std::array<std::vector<float>, kNumLines> lineStorage_{};
  std::array<float*, kNumLines> linePtr_{};
  std::array<size_t, kNumLines> lineCap_{};
  std::array<size_t, kNumLines> lineMask_{};
  std::array<size_t, kNumLines> delayLen_{};
  std::array<size_t, kNumLines> writePos_{};
  std::array<float, kNumLines> dampState_{};
  std::array<float, kNumLines> lineGain_{};

  std::vector<float> preDelayStorageL_;
  std::vector<float> preDelayStorageR_;
  float* prePtrL_ = nullptr;
  float* prePtrR_ = nullptr;
  size_t preCap_ = 0;
  size_t preMask_ = 0;
  size_t preDelaySamples_ = 0;
  size_t preWritePos_ = 0;
};

} // namespace dsplab
