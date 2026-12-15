#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "dsplab/rt_attributes.hpp"

namespace dsplab {

inline constexpr uint32_t kNumSynthParams = 19;

[[nodiscard]] inline float paramLinearToPhys(float normClamped, float lo, float hi) noexcept DSPLAB_NONBLOCKING {
  return lo + normClamped * (hi - lo);
}

[[nodiscard]] inline float paramPhysToLinear(float phys, float lo, float hi) noexcept DSPLAB_NONBLOCKING {
  return (std::clamp(phys, lo, hi) - lo) / (hi - lo);
}

/// Closed-form normalized [0, 1] -> physical parameter transfer functions (Pocket Gate E3).
[[nodiscard]] inline float paramNormToPhys(uint32_t paramId, float norm) noexcept DSPLAB_NONBLOCKING {
  const float safeNorm = std::isnan(norm) ? 0.0f : norm;
  const float n = std::clamp(safeNorm, 0.0f, 1.0f);

  switch (paramId) {
    case 0: // WAVEFORM (0=Sine, 1=Saw, 2=Square)
      return std::round(n * 2.0f);
    case 1: // CUTOFF_HZ [20, 18000] exponential
      return 20.0f * std::pow(900.0f, n);
    case 2: // RESONANCE_Q [0.5, 12.0]
      return paramLinearToPhys(n, 0.5f, 12.0f);
    case 3: // ATTACK_SEC [0.001, 2.0]
      return paramLinearToPhys(n, 0.001f, 2.0f);
    case 4: // DECAY_SEC [0.001, 3.0]
      return paramLinearToPhys(n, 0.001f, 3.0f);
    case 5: // SUSTAIN_LEVEL [0.0, 1.0]
      return paramLinearToPhys(n, 0.0f, 1.0f);
    case 6: // RELEASE_SEC [0.002, 4.0]
      return paramLinearToPhys(n, 0.002f, 4.0f);
    case 7: // DELAY_TIME_SEC [0.01, 1.5]
      return paramLinearToPhys(n, 0.01f, 1.5f);
    case 8: // DELAY_FEEDBACK [0.0, 0.92]
      return paramLinearToPhys(n, 0.0f, 0.92f);
    case 9: // DELAY_MIX [0.0, 1.0]
      return paramLinearToPhys(n, 0.0f, 1.0f);
    case 10: // MASTER_GAIN [0.0, 1.5]
      return paramLinearToPhys(n, 0.0f, 1.5f);
    case 11: // FILTER_ENV_AMT [-1.0, 1.0]
      return paramLinearToPhys(n, -1.0f, 1.0f);
    case 12: // LFO_RATE_HZ [0.05, 25.0] exponential
      return 0.05f * std::pow(500.0f, n);
    case 13: // LFO_DEPTH [0.0, 1.0]
      return paramLinearToPhys(n, 0.0f, 1.0f);
    case 14: // DRIVE [1.0, 8.0]
      return paramLinearToPhys(n, 1.0f, 8.0f);
    case 15: // FILTER_TYPE (0=SvfLowpass, 1=Ladder24dB)
      return std::round(n);
    case 16: // UNISON_VOICES {1..7}
      return 1.0f + std::round(n * 6.0f);
    case 17: // UNISON_DETUNE_CENTS [0.0, 50.0]
      return paramLinearToPhys(n, 0.0f, 50.0f);
    case 18: // PITCH_BEND_RANGE_SEMIS [1.0, 48.0]
      return paramLinearToPhys(n, 1.0f, 48.0f);
    default:
      return n;
  }
}

/// Closed-form inverse physical -> normalized [0, 1] transfer functions (Pocket Gate E3).
[[nodiscard]] inline float paramPhysToNorm(uint32_t paramId, float phys) noexcept DSPLAB_NONBLOCKING {
  const float p = std::isnan(phys) ? 0.0f : phys;

  switch (paramId) {
    case 0: // WAVEFORM
      return std::clamp(p, 0.0f, 2.0f) / 2.0f;
    case 1: // CUTOFF_HZ
      return std::log(std::clamp(p, 20.0f, 18000.0f) / 20.0f) / std::log(900.0f);
    case 2: // RESONANCE_Q
      return paramPhysToLinear(p, 0.5f, 12.0f);
    case 3: // ATTACK_SEC
      return paramPhysToLinear(p, 0.001f, 2.0f);
    case 4: // DECAY_SEC
      return paramPhysToLinear(p, 0.001f, 3.0f);
    case 5: // SUSTAIN_LEVEL
      return paramPhysToLinear(p, 0.0f, 1.0f);
    case 6: // RELEASE_SEC
      return paramPhysToLinear(p, 0.002f, 4.0f);
    case 7: // DELAY_TIME_SEC
      return paramPhysToLinear(p, 0.01f, 1.5f);
    case 8: // DELAY_FEEDBACK
      return paramPhysToLinear(p, 0.0f, 0.92f);
    case 9: // DELAY_MIX
      return paramPhysToLinear(p, 0.0f, 1.0f);
    case 10: // MASTER_GAIN
      return paramPhysToLinear(p, 0.0f, 1.5f);
    case 11: // FILTER_ENV_AMT
      return paramPhysToLinear(p, -1.0f, 1.0f);
    case 12: // LFO_RATE_HZ
      return std::log(std::clamp(p, 0.05f, 25.0f) / 0.05f) / std::log(500.0f);
    case 13: // LFO_DEPTH
      return paramPhysToLinear(p, 0.0f, 1.0f);
    case 14: // DRIVE
      return paramPhysToLinear(p, 1.0f, 8.0f);
    case 15: // FILTER_TYPE
      return std::clamp(p, 0.0f, 1.0f);
    case 16: // UNISON_VOICES
      return (std::clamp(p, 1.0f, 7.0f) - 1.0f) / 6.0f;
    case 17: // UNISON_DETUNE_CENTS
      return paramPhysToLinear(p, 0.0f, 50.0f);
    case 18: // PITCH_BEND_RANGE_SEMIS
      return paramPhysToLinear(p, 1.0f, 48.0f);
    default:
      return std::clamp(p, 0.0f, 1.0f);
  }
}

} // namespace dsplab
