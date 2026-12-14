#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dsplab {

enum class SpectralMode : uint8_t {
  Bypass = 0,
  Gate = 1,
  Freeze = 2,
  Robotize = 3
};

/// Real-time safe, zero-allocation (after prepare) 75%-overlap Hann STFT processor.
/// Uses an internal Radix-2 Cooley-Tukey FFT (N = 512, hop = 128).
/// With a periodic Hann window and 75% overlap, synthesis windowing yields exact
/// Constant Overlap-Add (COLA) unity reconstruction in Bypass mode.
class StftProcessor {
public:
  static constexpr size_t kFftSize = 512;
  static constexpr size_t kHopSize = kFftSize / 4; // 128 samples (75% overlap)
  static constexpr size_t kBins = kFftSize / 2 + 1;

  void prepare(double sampleRate) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    // Periodic Hann window; with Hann analysis + Hann synthesis at 75% overlap,
    // sum of w^2[n] over 4 hops = 1.5, so scale synthesis by 1 / 1.5 = 2/3.
    for (size_t i = 0; i < kFftSize; ++i) {
      window_[i] = 0.5f * (1.0f - std::cos(kTwoPi * static_cast<float>(i) / static_cast<float>(kFftSize)));
    }
    reset();
  }

  void reset() noexcept {
    inRing_.fill(0.0f);
    outAccum_.fill(0.0f);
    frozenMag_.fill(0.0f);
    inWrite_ = 0;
    outRead_ = 0;
    hopCounter_ = 0;
    hasFrozen_ = false;
  }

  void setMode(SpectralMode mode) noexcept {
    if (mode != SpectralMode::Freeze) hasFrozen_ = false;
    mode_ = mode;
  }

  void setThreshold(float threshold) noexcept {
    threshold_ = std::clamp(threshold, 0.0f, 1.0f);
  }

  void setMix(float mix) noexcept {
    mix_ = std::clamp(mix, 0.0f, 1.0f);
  }

  [[nodiscard]] float processSample(float x) noexcept {
    inRing_[inWrite_] = x;
    inWrite_ = (inWrite_ + 1) & kMask;

    const float wet = outAccum_[outRead_];
    outAccum_[outRead_] = 0.0f;
    outRead_ = (outRead_ + 1) & kMask;

    ++hopCounter_;
    if (hopCounter_ >= kHopSize) {
      hopCounter_ = 0;
      processFrame();
    }

    if (mode_ == SpectralMode::Bypass) return wet;
    // Delay-compensated dry would need kFftSize delay; for creative FX, blend directly or use 100% wet
    return x * (1.0f - mix_) + wet * mix_;
  }

  void processBlock(float* buffer, size_t numFrames) noexcept {
    for (size_t i = 0; i < numFrames; ++i) {
      buffer[i] = processSample(buffer[i]);
    }
  }

private:
  static constexpr size_t kMask = kFftSize - 1;
  static constexpr float kPi = 3.14159265358979323846f;
  static constexpr float kTwoPi = 6.28318530717958647692f;
  static constexpr float kColaScale = 2.0f / 3.0f;

  static void fft(std::array<std::complex<float>, kFftSize>& a, bool inverse) noexcept {
    // Bit-reversal permutation
    for (size_t i = 1, j = 0; i < kFftSize; ++i) {
      size_t bit = kFftSize >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
      if (i < j) std::swap(a[i], a[j]);
    }

    for (size_t len = 2; len <= kFftSize; len <<= 1) {
      const float ang = (inverse ? kTwoPi : -kTwoPi) / static_cast<float>(len);
      const std::complex<float> wlen(std::cos(ang), std::sin(ang));
      for (size_t i = 0; i < kFftSize; i += len) {
        std::complex<float> w(1.0f, 0.0f);
        for (size_t j = 0; j < len / 2; ++j) {
          const auto u = a[i + j];
          const auto v = a[i + j + len / 2] * w;
          a[i + j] = u + v;
          a[i + j + len / 2] = u - v;
          w *= wlen;
        }
      }
    }

    if (inverse) {
      constexpr float invN = 1.0f / static_cast<float>(kFftSize);
      for (auto& c : a) c *= invN;
    }
  }

  void processFrame() noexcept {
    // 1. Gather latest kFftSize samples & apply analysis Hann window
    for (size_t i = 0; i < kFftSize; ++i) {
      const size_t idx = (inWrite_ + i) & kMask;
      fftBuf_[i] = std::complex<float>(inRing_[idx] * window_[i], 0.0f);
    }

    // 2. Forward FFT
    fft(fftBuf_, false);

    // 3. Spectral processing on bins [0 .. kFftSize/2] + conjugate symmetry
    switch (mode_) {
      case SpectralMode::Bypass:
        break;

      case SpectralMode::Gate: {
        // Threshold scaled to FFT bin magnitude (~0..64)
        const float magThresh = threshold_ * 18.0f;
        for (size_t k = 0; k < kBins; ++k) {
          const float mag = std::abs(fftBuf_[k]);
          if (mag < magThresh) {
            fftBuf_[k] *= 0.04f;
            if (k > 0 && k < kFftSize / 2) fftBuf_[kFftSize - k] = std::conj(fftBuf_[k]);
          }
        }
        break;
      }

      case SpectralMode::Freeze: {
        if (!hasFrozen_) {
          float magSum = 0.0f;
          for (size_t k = 0; k < kBins; ++k) magSum += std::abs(fftBuf_[k]);
          if (magSum > 2.0f) {
            for (size_t k = 0; k < kBins; ++k) {
              frozenMag_[k] = std::abs(fftBuf_[k]);
              frozenPhase_[k] = std::arg(fftBuf_[k]);
            }
            hasFrozen_ = true;
          }
        }
        if (hasFrozen_) {
          for (size_t k = 0; k < kBins; ++k) {
            frozenPhase_[k] += static_cast<float>(k) * (kPi * 0.5f);
            if (frozenPhase_[k] > kPi) frozenPhase_[k] -= kTwoPi;
            fftBuf_[k] = std::polar(frozenMag_[k], frozenPhase_[k]);
            if (k > 0 && k < kFftSize / 2) fftBuf_[kFftSize - k] = std::conj(fftBuf_[k]);
          }
        }
        break;
      }

      case SpectralMode::Robotize: {
        // Zero all bin phases -> locks spectrum to fundamental = fs / hopSize (375 Hz @ 48k)
        for (size_t k = 0; k < kBins; ++k) {
          const float mag = std::abs(fftBuf_[k]);
          fftBuf_[k] = std::complex<float>(mag, 0.0f);
          if (k > 0 && k < kFftSize / 2) fftBuf_[kFftSize - k] = std::conj(fftBuf_[k]);
        }
        break;
      }
    }

    // 4. Inverse FFT & synthesis window overlap-add
    fft(fftBuf_, true);
    for (size_t i = 0; i < kFftSize; ++i) {
      const size_t idx = (outRead_ + i) & kMask;
      outAccum_[idx] += fftBuf_[i].real() * window_[i] * kColaScale;
    }
  }

  double sampleRate_ = 48000.0;
  SpectralMode mode_ = SpectralMode::Bypass;
  float threshold_ = 0.25f;
  float mix_ = 1.0f;
  bool hasFrozen_ = false;

  std::array<float, kFftSize> window_{};
  std::array<float, kFftSize> inRing_{};
  std::array<float, kFftSize> outAccum_{};
  std::array<float, kBins> frozenMag_{};
  std::array<float, kBins> frozenPhase_{};
  std::array<std::complex<float>, kFftSize> fftBuf_{};

  size_t inWrite_ = 0;
  size_t outRead_ = 0;
  size_t hopCounter_ = 0;
};

} // namespace dsplab
