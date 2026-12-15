#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "dsplab/rt_attributes.hpp"

namespace dsplab {

enum class Waveform : uint8_t {
  Sine = 0,
  Saw = 1,
  Square = 2
};

/// Band-limited PolyBLEP oscillator (Sine, Sawtooth, Square).
/// Smooths waveform discontinuities across sample boundaries to suppress aliasing.
class PolyBlepOscillator {
public:
  void prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    updatePhaseIncrement();
  }

  void reset(double phase = 0.0) noexcept {
    phase_ = phase - std::floor(phase);
  }

  void setWaveform(Waveform wf) noexcept { waveform_ = wf; }

  void setFrequency(double hz) noexcept {
    frequency_ = std::clamp(hz, 0.0, sampleRate_ * 0.49);
    updatePhaseIncrement();
  }

  [[nodiscard]] float next() noexcept DSPLAB_NONBLOCKING {
    float out = 0.0f;
    const double t = phase_;
    const double dt = phaseInc_;

    switch (waveform_) {
      case Waveform::Sine:
        out = static_cast<float>(std::sin(kTwoPi * t));
        break;

      case Waveform::Saw: {
        double raw = 2.0 * t - 1.0;
        raw -= polyBlep(t, dt);
        out = static_cast<float>(raw);
        break;
      }

      case Waveform::Square: {
        const bool firstHalf = (t < 0.5);
        double raw = firstHalf ? 1.0 : -1.0;
        raw += polyBlep(t, dt);
        const double shifted = firstHalf ? std::min(t + 0.5, std::nextafter(1.0, 0.0)) : (t - 0.5);
        raw -= polyBlep(shifted, dt);
        out = static_cast<float>(raw);
        break;
      }
    }

    phase_ += dt;
    if (phase_ >= 1.0) phase_ -= 1.0;
    return out;
  }

private:
  static constexpr double kTwoPi = 6.283185307179586476925286766559;

  static double polyBlep(double t, double dt) noexcept {
    if (dt <= 0.0) return 0.0;
    if (t < dt) {
      t /= dt;
      return t + t - t * t - 1.0;
    }
    if (t > 1.0 - dt) {
      t = (t - 1.0) / dt;
      return t * t + t + t + 1.0;
    }
    return 0.0;
  }

  void updatePhaseIncrement() noexcept {
    phaseInc_ = frequency_ / sampleRate_;
  }

  double sampleRate_ = 48000.0;
  double frequency_ = 440.0;
  double phase_ = 0.0;
  double phaseInc_ = 440.0 / 48000.0;
  Waveform waveform_ = Waveform::Saw;
};

} // namespace dsplab
