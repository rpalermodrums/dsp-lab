#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "dsplab/oscillator.hpp"
#include "dsplab/rt_attributes.hpp"
#include "dsplab/simd.hpp"

namespace dsplab {

struct StereoSample {
  float left = 0.0f;
  float right = 0.0f;
};

/// In-oscillator unison engine (1–7 voices) with symmetric detune in cents,
/// deterministic phase spread, and constant-power stereo L/R panning.
/// When unisonVoices == 1, output is bit-for-bit identical to a single
/// PolyBlepOscillator centered (L = R = osc.next()).
class UnisonOscillator {
public:
  static constexpr int kMaxUnisonVoices = 7;

  void prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    for (auto& osc : oscs_) {
      osc.prepare(sampleRate_);
    }
    updateVoiceLayout();
  }

  void reset(double basePhase = 0.0) noexcept {
    oscs_[0].reset(basePhase);
    // Deterministic golden-ratio phase spread for unison sub-voices to prevent
    // coherent startup transient spikes while keeping renders 100% reproducible.
    constexpr double kGoldenRatioConj = 0.6180339887498949;
    for (size_t i = 1; i < static_cast<size_t>(kMaxUnisonVoices); ++i) {
      oscs_[i].reset(basePhase + static_cast<double>(i) * kGoldenRatioConj);
    }
  }

  void setWaveform(Waveform wf) noexcept {
    waveform_ = wf;
    for (auto& osc : oscs_) {
      osc.setWaveform(wf);
    }
  }

  void setFrequency(double hz) noexcept {
    baseFrequency_ = std::max(0.0, hz);
    updateFrequencies();
  }

  void setUnison(int voices, float detuneCents) noexcept {
    const int clampedVoices = std::clamp(voices, 1, kMaxUnisonVoices);
    const float clampedDetune = std::clamp(detuneCents, 0.0f, 50.0f);
    if (clampedVoices == unisonVoices_ && clampedDetune == detuneCents_) {
      return;
    }
    unisonVoices_ = clampedVoices;
    detuneCents_ = clampedDetune;
    updateVoiceLayout();
  }

  [[nodiscard]] int unisonVoices() const noexcept { return unisonVoices_; }
  [[nodiscard]] float detuneCents() const noexcept { return detuneCents_; }

  [[nodiscard]] StereoSample next() noexcept DSPLAB_NONBLOCKING {
    if (unisonVoices_ == 1) {
      const float s = oscs_[0].next();
      return {s, s};
    }

    alignas(16) float samples[8]{};
    for (int i = 0; i < unisonVoices_; ++i) {
      samples[i] = oscs_[static_cast<size_t>(i)].next();
    }

    const SimdFloat4 s0 = SimdFloat4::load(samples);
    const SimdFloat4 pL0 = SimdFloat4::load(panL_.data());
    const SimdFloat4 pR0 = SimdFloat4::load(panR_.data());

    SimdFloat4 accL = s0 * pL0;
    SimdFloat4 accR = s0 * pR0;

    if (unisonVoices_ > 4) {
      const SimdFloat4 s1 = SimdFloat4::load(samples + 4);
      const SimdFloat4 pL1 = SimdFloat4::load(panL_.data() + 4);
      const SimdFloat4 pR1 = SimdFloat4::load(panR_.data() + 4);
      accL = SimdFloat4::fma(s1, pL1, accL);
      accR = SimdFloat4::fma(s1, pR1, accR);
    }

    return {
        accL.horizontalSum() * gainScale_,
        accR.horizontalSum() * gainScale_
    };
  }

private:
  static constexpr double kHalfPi = 1.5707963267948966192313216916398;

  void updateVoiceLayout() noexcept {
    panL_.fill(0.0f);
    panR_.fill(0.0f);

    if (unisonVoices_ == 1) {
      panL_[0] = 1.0f;
      panR_[0] = 1.0f;
      gainScale_ = 1.0f;
    } else {
      gainScale_ = 1.0f / std::sqrt(static_cast<float>(unisonVoices_));
      for (int i = 0; i < unisonVoices_; ++i) {
        // Symmetric position in [-1.0, +1.0]
        const double pos = (2.0 * static_cast<double>(i) / static_cast<double>(unisonVoices_ - 1)) - 1.0;
        // Constant-power panning: theta in [0, pi/2], cos^2(theta) + sin^2(theta) == 1
        const double theta = 0.5 * (pos + 1.0) * kHalfPi;
        panL_[static_cast<size_t>(i)] = static_cast<float>(std::cos(theta));
        panR_[static_cast<size_t>(i)] = static_cast<float>(std::sin(theta));
      }
    }

    updateFrequencies();
  }

  void updateFrequencies() noexcept {
    if (unisonVoices_ == 1) {
      oscs_[0].setFrequency(baseFrequency_);
      return;
    }
    for (int i = 0; i < unisonVoices_; ++i) {
      const double pos = (2.0 * static_cast<double>(i) / static_cast<double>(unisonVoices_ - 1)) - 1.0;
      const double cents = pos * static_cast<double>(detuneCents_);
      const double ratio = std::exp2(cents / 1200.0);
      oscs_[static_cast<size_t>(i)].setFrequency(baseFrequency_ * ratio);
    }
  }

  std::array<PolyBlepOscillator, static_cast<size_t>(kMaxUnisonVoices)> oscs_{};
  alignas(16) std::array<float, 8> panL_{1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
  alignas(16) std::array<float, 8> panR_{1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};

  double sampleRate_ = 48000.0;
  double baseFrequency_ = 440.0;
  Waveform waveform_ = Waveform::Saw;
  int unisonVoices_ = 1;
  float detuneCents_ = 12.0f;
  float gainScale_ = 1.0f;
};

} // namespace dsplab
