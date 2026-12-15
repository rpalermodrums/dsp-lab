#pragma once

#include <cstddef>
#include <cstdint>

#include "dsplab/dynamics_fx.hpp"
#include "dsplab/fdn_reverb.hpp"
#include "dsplab/modulation_fx.hpp"
#include "dsplab/rt_attributes.hpp"

namespace dsplab {

/// 2-in/2-out stereo master FX processor chain:
/// StereoChorus -> StereoPhaser -> LookaheadCompressorLimiter -> FdnReverb8.
/// Zero allocations and zero locks inside process() / reset() / setParam().
class DspEffectProcessor {
public:
  enum ParamId : uint32_t {
    ChorusMix = 0,
    PhaserMix = 1,
    CompThreshDb = 2,
    CompRatio = 3,
    LimiterCeilingDb = 4,
    ReverbMix = 5,
    ReverbDecay = 6,
    ReverbDamping = 7
  };

  void prepare(double sampleRate, size_t maxBlockSize = 512) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    chorus_.prepare(sampleRate_, maxBlockSize);
    phaser_.prepare(sampleRate_, maxBlockSize);
    dynamics_.prepare(sampleRate_, maxBlockSize);
    reverb_.prepare(sampleRate_, maxBlockSize);
    reset();
  }

  void reset() noexcept DSPLAB_NONBLOCKING {
    chorus_.reset();
    phaser_.reset();
    dynamics_.reset();
    reverb_.reset();
  }

  void setParam(uint32_t paramId, float value) noexcept DSPLAB_NONBLOCKING {
    switch (paramId) {
      case ChorusMix:
        chorus_.setMix(value);
        break;
      case PhaserMix:
        phaser_.setMix(value);
        break;
      case CompThreshDb:
        dynamics_.setThresholdDb(value);
        break;
      case CompRatio:
        dynamics_.setRatio(value);
        break;
      case LimiterCeilingDb:
        dynamics_.setCeilingDb(value);
        break;
      case ReverbMix:
        reverb_.setMix(value);
        break;
      case ReverbDecay:
        reverb_.setDecay(value);
        break;
      case ReverbDamping:
        reverb_.setDamping(value);
        break;
      default:
        break;
    }
  }

  enum BypassBit : uint32_t {
    kBypassChorus = 1u << 0,
    kBypassPhaser = 1u << 1,
    kBypassCompLimiter = 1u << 2,
    kBypassFdnReverb = 1u << 3
  };

  void setBypassMask(uint32_t mask) noexcept DSPLAB_NONBLOCKING {
    bypassMask_ = mask;
  }

  [[nodiscard]] uint32_t getBypassMask() const noexcept DSPLAB_NONBLOCKING {
    return bypassMask_;
  }

  [[nodiscard]] size_t latencySamples() const noexcept DSPLAB_NONBLOCKING {
    return ((bypassMask_ & kBypassCompLimiter) != 0u) ? 0u : dynamics_.latencySamples();
  }

  [[nodiscard]] size_t tailSamples() const noexcept DSPLAB_NONBLOCKING {
    const size_t dynTail = ((bypassMask_ & kBypassCompLimiter) != 0u) ? 0u : dynamics_.tailSamples();
    const size_t revTail = ((bypassMask_ & kBypassFdnReverb) != 0u) ? 0u : reverb_.tailSamples();
    return dynTail + revTail;
  }

  [[nodiscard]] StereoChorus& chorus() noexcept { return chorus_; }
  [[nodiscard]] StereoPhaser& phaser() noexcept { return phaser_; }
  [[nodiscard]] LookaheadCompressorLimiter& dynamics() noexcept { return dynamics_; }
  [[nodiscard]] FdnReverb8& reverb() noexcept { return reverb_; }

  void process(const float* inL, const float* inR, float* outL, float* outR,
               size_t numFrames) noexcept DSPLAB_NONBLOCKING {
    const bool bypassChorus = (bypassMask_ & kBypassChorus) != 0u;
    const bool bypassPhaser = (bypassMask_ & kBypassPhaser) != 0u;
    const bool bypassDyn = (bypassMask_ & kBypassCompLimiter) != 0u;
    const bool bypassRev = (bypassMask_ & kBypassFdnReverb) != 0u;

    for (size_t i = 0; i < numFrames; ++i) {
      float sL = inL[i];
      float sR = inR[i];

      float chL = sL;
      float chR = sR;
      if (!bypassChorus) {
        chorus_.processSample(sL, sR, chL, chR);
      }

      float phL = chL;
      float phR = chR;
      if (!bypassPhaser) {
        phaser_.processSample(chL, chR, phL, phR);
      }

      float dynL = phL;
      float dynR = phR;
      if (!bypassDyn) {
        dynamics_.processSample(phL, phR, dynL, dynR, phL, phR);
      }

      float revL = dynL;
      float revR = dynR;
      if (!bypassRev) {
        reverb_.processSample(dynL, dynR, revL, revR);
      }

      outL[i] = revL;
      outR[i] = revR;
    }
  }

private:
  double sampleRate_ = 48000.0;
  uint32_t bypassMask_ = 0;
  StereoChorus chorus_;
  StereoPhaser phaser_;
  LookaheadCompressorLimiter dynamics_;
  FdnReverb8 reverb_;
};

} // namespace dsplab
