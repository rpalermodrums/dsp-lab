#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

#include "dsplab/rt_attributes.hpp"

namespace dsplab {

/// Feed-forward stereo linked RMS/peak compressor followed by a pre-allocated ~1.5 ms
/// lookahead brickwall limiter. Supports optional external stereo sidechain (scL, scR).
/// Zero allocations and zero locks inside process() / processSample().
class LookaheadCompressorLimiter {
public:
  void prepare(double sampleRate, size_t /*maxBlockSize*/ = 512) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    lookaheadSamples_ = std::max<size_t>(1, static_cast<size_t>(std::lround(0.0015 * sampleRate_)));

    size_t cap = 1;
    while (cap < lookaheadSamples_ + 8) cap <<= 1;
    delayStorageL_.assign(cap, 0.0f);
    delayStorageR_.assign(cap, 0.0f);
    reqGainStorage_.assign(lookaheadSamples_, 1.0f);

    delayPtrL_ = delayStorageL_.data();
    delayPtrR_ = delayStorageR_.data();
    reqGainPtr_ = reqGainStorage_.data();
    delayCap_ = cap;
    delayMask_ = cap - 1;

    updateEnvelopeCoeffs();
    setThresholdDb(thresholdDb_);
    setRatio(ratio_);
    setCeilingDb(ceilingDb_);
    reset();
  }

  void reset() noexcept DSPLAB_NONBLOCKING {
    for (size_t i = 0; i < delayCap_; ++i) {
      delayPtrL_[i] = 0.0f;
      delayPtrR_[i] = 0.0f;
    }
    for (size_t i = 0; i < lookaheadSamples_; ++i) {
      reqGainPtr_[i] = 1.0f;
    }
    writePos_ = 0;
    reqWritePos_ = 0;
    compEnvSq_ = 0.0f;
    compGainDb_ = 0.0f;
    limGain_ = 1.0f;
  }

  void setThresholdDb(float db) noexcept DSPLAB_NONBLOCKING {
    thresholdDb_ = std::clamp(db, -60.0f, 0.0f);
  }

  void setRatio(float ratio) noexcept DSPLAB_NONBLOCKING {
    ratio_ = std::clamp(ratio, 1.0f, 20.0f);
  }

  void setCeilingDb(float db) noexcept DSPLAB_NONBLOCKING {
    ceilingDb_ = std::clamp(db, -36.0f, 0.0f);
    ceilingLin_ = std::pow(10.0f, ceilingDb_ * 0.05f);
  }

  void setAttackReleaseMs(float attackMs, float releaseMs) noexcept DSPLAB_NONBLOCKING {
    compAttackMs_ = std::clamp(attackMs, 0.2f, 200.0f);
    compReleaseMs_ = std::clamp(releaseMs, 5.0f, 1000.0f);
    updateEnvelopeCoeffs();
  }

  [[nodiscard]] float thresholdDb() const noexcept DSPLAB_NONBLOCKING { return thresholdDb_; }
  [[nodiscard]] float ratio() const noexcept DSPLAB_NONBLOCKING { return ratio_; }
  [[nodiscard]] float ceilingDb() const noexcept DSPLAB_NONBLOCKING { return ceilingDb_; }
  [[nodiscard]] float ceilingLinear() const noexcept DSPLAB_NONBLOCKING { return ceilingLin_; }

  [[nodiscard]] size_t latencySamples() const noexcept DSPLAB_NONBLOCKING {
    return lookaheadSamples_;
  }

  [[nodiscard]] size_t tailSamples() const noexcept DSPLAB_NONBLOCKING {
    return lookaheadSamples_ + releaseTailSamples_;
  }

  void processSample(float inL, float inR, float& outL, float& outR,
                     float scL, float scR) noexcept DSPLAB_NONBLOCKING {
    if (delayCap_ == 0 || lookaheadSamples_ == 0) {
      outL = std::clamp(inL, -ceilingLin_, ceilingLin_);
      outR = std::clamp(inR, -ceilingLin_, ceilingLin_);
      return;
    }

    // 1. Linked stereo RMS + peak hybrid detector on (scL, scR)
    const float detMeanSq = 0.5f * (scL * scL + scR * scR);
    const float detPeakSq = std::max(scL * scL, scR * scR);
    const float detEnergy = 0.5f * (detMeanSq + detPeakSq);

    const float rmsAlpha = (detEnergy > compEnvSq_) ? rmsAttackAlpha_ : rmsReleaseAlpha_;
    compEnvSq_ += rmsAlpha * (detEnergy - compEnvSq_);
    if (compEnvSq_ < 1.0e-20f) compEnvSq_ = 0.0f;

    float targetRedDb = 0.0f;
    if (compEnvSq_ > 1.0e-12f && ratio_ > 1.001f) {
      const float levelDb = 10.0f * std::log10(compEnvSq_);
      if (levelDb > thresholdDb_) {
        const float overDb = levelDb - thresholdDb_;
        targetRedDb = overDb * (1.0f - 1.0f / ratio_);
      }
    }

    const float compAlpha = (targetRedDb > compGainDb_) ? compAttackAlpha_ : compReleaseAlpha_;
    compGainDb_ += compAlpha * (targetRedDb - compGainDb_);
    if (compGainDb_ < 1.0e-6f) compGainDb_ = 0.0f;

    const float compGainLin = (compGainDb_ > 0.0f) ? std::pow(10.0f, -compGainDb_ * 0.05f) : 1.0f;
    const float compL = inL * compGainLin;
    const float compR = inR * compGainLin;

    // 2. Lookahead brickwall limiter (~1.5 ms)
    const float inPeak = std::max(std::fabs(compL), std::fabs(compR));
    const float reqGain = (inPeak > ceilingLin_ && inPeak > 1.0e-12f) ? (ceilingLin_ / inPeak) : 1.0f;

    // Read delayed audio from lookaheadSamples_ ago, then push current compressed audio
    const size_t readPos = (writePos_ + delayCap_ - lookaheadSamples_) & delayMask_;
    const float delayedL = delayPtrL_[readPos];
    const float delayedR = delayPtrR_[readPos];

    delayPtrL_[writePos_] = compL;
    delayPtrR_[writePos_] = compR;
    writePos_ = (writePos_ + 1) & delayMask_;

    // Update sliding lookahead required-gain window
    reqGainPtr_[reqWritePos_] = reqGain;
    reqWritePos_ += 1;
    if (reqWritePos_ >= lookaheadSamples_) reqWritePos_ = 0;

    float minReqGain = 1.0f;
    for (size_t k = 0; k < lookaheadSamples_; ++k) {
      if (reqGainPtr_[k] < minReqGain) minReqGain = reqGainPtr_[k];
    }

    if (minReqGain < limGain_) {
      limGain_ += limAttackAlpha_ * (minReqGain - limGain_);
    } else {
      limGain_ += limReleaseAlpha_ * (minReqGain - limGain_);
    }

    // Guarantee strict brickwall ceiling at the exact delayed sample exit
    const float delayedPeak = std::max(std::fabs(delayedL), std::fabs(delayedR));
    const float hardMaxGain =
        (delayedPeak > ceilingLin_ && delayedPeak > 1.0e-12f) ? (ceilingLin_ / delayedPeak) : 1.0f;
    const float appliedGain = std::min(limGain_, hardMaxGain);
    limGain_ = appliedGain;

    outL = std::clamp(delayedL * appliedGain, -ceilingLin_, ceilingLin_);
    outR = std::clamp(delayedR * appliedGain, -ceilingLin_, ceilingLin_);
  }

  void process(const float* inL, const float* inR, float* outL, float* outR, size_t numFrames,
               const float* scL = nullptr, const float* scR = nullptr) noexcept DSPLAB_NONBLOCKING {
    const bool hasExtSc = (scL != nullptr && scR != nullptr);
    for (size_t i = 0; i < numFrames; ++i) {
      const float xL = inL[i];
      const float xR = inR[i];
      const float detL = hasExtSc ? scL[i] : xL;
      const float detR = hasExtSc ? scR[i] : xR;
      float yL = 0.0f;
      float yR = 0.0f;
      processSample(xL, xR, yL, yR, detL, detR);
      outL[i] = yL;
      outR[i] = yR;
    }
  }

private:
  void updateEnvelopeCoeffs() noexcept DSPLAB_NONBLOCKING {
    const auto alphaForMs = [this](float ms) noexcept -> float {
      const double tau = std::max(1.0, (static_cast<double>(ms) * 0.001) * sampleRate_);
      return static_cast<float>(1.0 - std::exp(-1.0 / tau));
    };
    rmsAttackAlpha_ = alphaForMs(2.5f);
    rmsReleaseAlpha_ = alphaForMs(40.0f);
    compAttackAlpha_ = alphaForMs(compAttackMs_);
    compReleaseAlpha_ = alphaForMs(compReleaseMs_);

    const double limAttackSamples = std::max(1.0, static_cast<double>(lookaheadSamples_) * 0.35);
    limAttackAlpha_ = static_cast<float>(1.0 - std::exp(-1.0 / limAttackSamples));
    limReleaseAlpha_ = alphaForMs(55.0f);
    releaseTailSamples_ = static_cast<size_t>((static_cast<double>(compReleaseMs_) * 0.001) * sampleRate_);
  }

  double sampleRate_ = 48000.0;
  size_t lookaheadSamples_ = 72; // ~1.5 ms at 48 kHz
  size_t releaseTailSamples_ = 3840;

  float thresholdDb_ = -12.0f;
  float ratio_ = 3.0f;
  float ceilingDb_ = -0.3f;
  float ceilingLin_ = 0.96605087f;
  float compAttackMs_ = 5.0f;
  float compReleaseMs_ = 80.0f;

  float rmsAttackAlpha_ = 0.01f;
  float rmsReleaseAlpha_ = 0.001f;
  float compAttackAlpha_ = 0.005f;
  float compReleaseAlpha_ = 0.0003f;
  float limAttackAlpha_ = 0.04f;
  float limReleaseAlpha_ = 0.0004f;

  float compEnvSq_ = 0.0f;
  float compGainDb_ = 0.0f;
  float limGain_ = 1.0f;

  std::vector<float> delayStorageL_;
  std::vector<float> delayStorageR_;
  std::vector<float> reqGainStorage_;
  float* delayPtrL_ = nullptr;
  float* delayPtrR_ = nullptr;
  float* reqGainPtr_ = nullptr;
  size_t delayCap_ = 0;
  size_t delayMask_ = 0;
  size_t writePos_ = 0;
  size_t reqWritePos_ = 0;
};

} // namespace dsplab
