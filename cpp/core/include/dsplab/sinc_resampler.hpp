#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace dsplab {

/// High-precision Kaiser-windowed polyphase sinc resampler (`dsplab_sinc/v1`).
/// - `beta = 8.6`, 0th-order modified Bessel `I0` power series
/// - 32 taps per branch x 256 polyphase branches (+1 guard branch) with linear sub-branch interpolation
/// - Anti-aliasing cutoff scaled by `min(1.0, targetSr / srcSr) * 0.47`
/// - Unity DC-normalized per polyphase branch
/// - Exact linear-phase delay compensation so output frame 0 aligns with input frame 0
class KaiserSincResampler {
public:
  static constexpr size_t kTaps = 32;
  static constexpr size_t kHalfTaps = kTaps / 2; // 16
  static constexpr size_t kBranches = 256;
  static constexpr double kBeta = 8.6;

  [[nodiscard]] static size_t outputFrames(size_t inFrames, double srcSr, double targetSr) noexcept {
    if (inFrames == 0 || !(srcSr > 0.0) || !(targetSr > 0.0) ||
        !std::isfinite(srcSr) || !std::isfinite(targetSr)) {
      return 0;
    }
    const double raw = static_cast<double>(inFrames) * (targetSr / srcSr);
    if (!(raw > 0.0) || !std::isfinite(raw)) {
      return 0;
    }
    return static_cast<size_t>(std::llround(raw));
  }

  /// Build the Kaiser-windowed sinc polyphase table for a given `(srcSr, targetSr)` pair.
  void prepare(double srcSr, double targetSr) noexcept {
    srcSr_ = (srcSr > 0.0 && std::isfinite(srcSr)) ? srcSr : 48000.0;
    targetSr_ = (targetSr > 0.0 && std::isfinite(targetSr)) ? targetSr : 48000.0;

    const double fc = std::min(1.0, targetSr_ / srcSr_) * 0.47;
    const double invI0Beta = 1.0 / besselI0(kBeta);
    constexpr double kRadius = static_cast<double>(kHalfTaps); // 16.0

    for (size_t b = 0; b <= kBranches; ++b) {
      const double frac = static_cast<double>(b) / static_cast<double>(kBranches);
      double sum = 0.0;
      for (size_t t = 0; t < kTaps; ++t) {
        // Distance from input sample (iPos - kHalfTaps + 1 + t) to fractional pos (iPos + frac)
        const double d = (static_cast<double>(kHalfTaps - 1) - static_cast<double>(t)) + frac;
        const double norm = d / kRadius;
        double w = 0.0;
        const double rad2 = 1.0 - norm * norm;
        if (rad2 > 0.0) {
          w = besselI0(kBeta * std::sqrt(rad2)) * invI0Beta;
        }
        const double x = 2.0 * fc * d;
        const double s = (std::abs(x) < 1.0e-12) ? 1.0 : (std::sin(kPi * x) / (kPi * x));
        const double coeff = s * w;
        table_[b][t] = coeff;
        sum += coeff;
      }
      if (std::abs(sum) > 1.0e-15) {
        const double invSum = 1.0 / sum;
        for (size_t t = 0; t < kTaps; ++t) {
          table_[b][t] *= invSum;
        }
      }
    }
    prepared_ = true;
  }

  /// Resample stereo planar buffers with zero implicit gain, fades, or crop expansion.
  /// Returns 0 on success, negative error code on invalid arguments or insufficient capacity.
  int32_t resampleStereo(const float* inL, const float* inR, size_t inFrames,
                         double srcSr, double targetSr,
                         float* outL, float* outR, size_t outCapacity,
                         size_t* outWritten) noexcept {
    if (!(srcSr > 0.0) || !(targetSr > 0.0) ||
        !std::isfinite(srcSr) || !std::isfinite(targetSr)) {
      return -1;
    }
    if (inFrames == 0) {
      if (outWritten) *outWritten = 0;
      return 0;
    }
    if (!inL || !inR || !outL || !outR) {
      return -1;
    }

    const size_t reqFrames = outputFrames(inFrames, srcSr, targetSr);
    if (outCapacity < reqFrames) {
      return -2;
    }

    if (!prepared_ || srcSr != srcSr_ || targetSr != targetSr_) {
      prepare(srcSr, targetSr);
    }

    const double step = srcSr / targetSr;
    constexpr int64_t kTapOffset = static_cast<int64_t>(kHalfTaps) - 1; // 15

    for (size_t outIdx = 0; outIdx < reqFrames; ++outIdx) {
      const double pos = static_cast<double>(outIdx) * step;
      const int64_t iPos = static_cast<int64_t>(std::floor(pos));
      const double frac = pos - static_cast<double>(iPos);

      const double branchPos = frac * static_cast<double>(kBranches);
      size_t b0 = static_cast<size_t>(branchPos);
      if (b0 >= kBranches) {
        b0 = kBranches - 1;
      }
      const double alpha = branchPos - static_cast<double>(b0);

      const auto& row0 = table_[b0];
      const auto& row1 = table_[b0 + 1];
      const int64_t baseIdx = iPos - kTapOffset;

      double accL = 0.0;
      double accR = 0.0;
      for (size_t t = 0; t < kTaps; ++t) {
        const double h = row0[t] + alpha * (row1[t] - row0[t]);
        const int64_t k = baseIdx + static_cast<int64_t>(t);
        accL += h * static_cast<double>(sampleOddReflected(inL, inFrames, k));
        accR += h * static_cast<double>(sampleOddReflected(inR, inFrames, k));
      }

      outL[outIdx] = static_cast<float>(accL);
      outR[outIdx] = static_cast<float>(accR);
    }

    if (outWritten) {
      *outWritten = reqFrames;
    }
    return 0;
  }

  /// Modified Bessel function of the first kind, order 0 (`I0(x)`).
  [[nodiscard]] static double besselI0(double x) noexcept {
    double sum = 1.0;
    double term = 1.0;
    const double halfX = 0.5 * x;
    const double halfX2 = halfX * halfX;
    for (int k = 1; k <= 32; ++k) {
      const double invK = 1.0 / static_cast<double>(k);
      term *= halfX2 * (invK * invK);
      sum += term;
      if (term < sum * 1.0e-16) {
        break;
      }
    }
    return sum;
  }

private:
  static constexpr double kPi = 3.14159265358979323846264338327950288;

  /// Odd-symmetric boundary reflection preserves both DC continuity and linear slope at buffer edges
  /// without introducing startup/shutdown step discontinuities or implicit fades.
  [[nodiscard]] static float sampleOddReflected(const float* buf, size_t len, int64_t idx) noexcept {
    if (idx >= 0 && static_cast<size_t>(idx) < len) {
      const float s = buf[static_cast<size_t>(idx)];
      return std::isfinite(s) ? s : 0.0f;
    }
    if (len == 1) {
      const float s0 = buf[0];
      return std::isfinite(s0) ? s0 : 0.0f;
    }
    if (idx < 0) {
      const size_t mirror = std::min<size_t>(static_cast<size_t>(-idx), len - 1);
      const float s0 = std::isfinite(buf[0]) ? buf[0] : 0.0f;
      const float sm = std::isfinite(buf[mirror]) ? buf[mirror] : 0.0f;
      return 2.0f * s0 - sm;
    }
    const size_t over = static_cast<size_t>(idx) - (len - 1);
    const size_t mirror = (over < len) ? (len - 1 - over) : 0;
    const float sEnd = std::isfinite(buf[len - 1]) ? buf[len - 1] : 0.0f;
    const float sm = std::isfinite(buf[mirror]) ? buf[mirror] : 0.0f;
    return 2.0f * sEnd - sm;
  }

  double srcSr_ = 48000.0;
  double targetSr_ = 48000.0;
  bool prepared_ = false;
  std::array<std::array<double, kTaps>, kBranches + 1> table_{};
};

} // namespace dsplab
