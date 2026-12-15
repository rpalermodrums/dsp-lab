#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dsplab {

/// Pitch-preserving stereo time-stretcher with Laroche-Dolson identity phase-locking
/// and spectral-flux transient phase reset (`dsplab_pvoc_transient/v1`).
/// - `N = 1024` Radix-2 FFT, `Hs = 256` synthesis hop (75% overlap periodic Hann COLA)
/// - Floating-point analysis advance `Ha = Hs / stretchRatio` (`> 1` slower/longer, `< 1` faster/shorter)
/// - Compensated window pre-padding so output length equals `round(inFrames * stretchRatio)`
class TransientPhaseVocoder {
public:
  static constexpr size_t kFftSize = 1024;
  static constexpr size_t kHopSize = 256; // 75% overlap
  static constexpr size_t kBins = kFftSize / 2 + 1; // 513

  TransientPhaseVocoder() noexcept {
    for (size_t i = 0; i < kFftSize; ++i) {
      window_[i] = 0.5 * (1.0 - std::cos(kTwoPi * static_cast<double>(i) / static_cast<double>(kFftSize)));
    }
  }

  [[nodiscard]] static size_t outputFrames(size_t inFrames, double stretchRatio) noexcept {
    if (inFrames == 0 || !(stretchRatio > 0.0) || !std::isfinite(stretchRatio)) {
      return 0;
    }
    const double raw = static_cast<double>(inFrames) * stretchRatio;
    if (!(raw > 0.0) || !std::isfinite(raw)) {
      return 0;
    }
    return static_cast<size_t>(std::llround(raw));
  }

  int32_t timeStretchStereo(const float* inL, const float* inR, size_t inFrames,
                            double sampleRate, double stretchRatio,
                            float* outL, float* outR, size_t outCapacity,
                            size_t* outWritten) const {
    if (!(sampleRate > 0.0) || !std::isfinite(sampleRate) ||
        !(stretchRatio > 0.0) || !std::isfinite(stretchRatio)) {
      return -1;
    }
    if (inFrames == 0) {
      if (outWritten) *outWritten = 0;
      return 0;
    }
    if (!inL || !inR || !outL || !outR) {
      return -1;
    }

    const size_t reqFrames = outputFrames(inFrames, stretchRatio);
    if (outCapacity < reqFrames) {
      return -2;
    }
    if (reqFrames == 0) {
      if (outWritten) *outWritten = 0;
      return 0;
    }

    constexpr size_t kOutOffset = kFftSize - kHopSize; // 768 frames ensures full 4-way COLA at frame 0
    const size_t numHops = (kOutOffset + reqFrames) / kHopSize + 3;
    const size_t accumLen = numHops * kHopSize + kFftSize;

    std::vector<double> accumL(accumLen, 0.0);
    std::vector<double> accumR(accumLen, 0.0);

    const double ha = static_cast<double>(kHopSize) / stretchRatio;

    std::array<std::complex<double>, kFftSize> fftL{};
    std::array<std::complex<double>, kFftSize> fftR{};
    std::array<double, kBins> magL{};
    std::array<double, kBins> magR{};
    std::array<double, kBins> phiL{};
    std::array<double, kBins> phiR{};
    std::array<double, kBins> prevMagL{};
    std::array<double, kBins> prevMagR{};
    std::array<double, kBins> prevPhiL{};
    std::array<double, kBins> prevPhiR{};
    std::array<double, kBins> synthPhiL{};
    std::array<double, kBins> synthPhiR{};

    std::vector<size_t> peaks;
    peaks.reserve(kBins / 2);

    double fluxRunningAvg = 0.0;
    size_t transientCooldown = 0;

    for (size_t m = 0; m < numHops; ++m) {
      const size_t sStart = m * kHopSize;
      const double outCenter =
          static_cast<double>(sStart + kFftSize / 2) - static_cast<double>(kOutOffset);
      const double aCenter = outCenter / stretchRatio;
      const double aStart = aCenter - static_cast<double>(kFftSize / 2);

      // 1. Fractional linear-interpolated analysis frame extraction + periodic Hann window
      for (size_t n = 0; n < kFftSize; ++n) {
        const double srcPos = aStart + static_cast<double>(n);
        const double w = window_[n];
        fftL[n] = std::complex<double>(sampleLinear(inL, inFrames, srcPos) * w, 0.0);
        fftR[n] = std::complex<double>(sampleLinear(inR, inFrames, srcPos) * w, 0.0);
      }

      // 2. Forward Radix-2 FFT
      fftRadix2(fftL, false);
      fftRadix2(fftR, false);

      double flux = 0.0;
      double magSum = 0.0;
      for (size_t k = 0; k < kBins; ++k) {
        magL[k] = std::abs(fftL[k]);
        phiL[k] = std::arg(fftL[k]);
        magR[k] = std::abs(fftR[k]);
        phiR[k] = std::arg(fftR[k]);

        magSum += 0.5 * (magL[k] + magR[k]);
        const double dL = magL[k] - prevMagL[k];
        const double dR = magR[k] - prevMagR[k];
        if (dL > 0.0) flux += 0.5 * dL;
        if (dR > 0.0) flux += 0.5 * dR;
      }

      // 3. Spectral-flux transient detection (> 2.5x running average) vs identity phase-locking
      if (m == 0) {
        synthPhiL = phiL;
        synthPhiR = phiR;
        fluxRunningAvg = std::max(flux, 0.05 * magSum);
        transientCooldown = 2;
      } else {
        if (transientCooldown > 0) {
          --transientCooldown;
        }
        const bool isTransient =
            (m > 2) &&
            (transientCooldown == 0) &&
            (fluxRunningAvg > 1.0e-9) &&
            (flux > 2.5 * fluxRunningAvg) &&
            (flux > 0.12 * magSum);

        fluxRunningAvg = 0.85 * fluxRunningAvg + 0.15 * std::max(flux, 0.02 * magSum);

        if (isTransient) {
          // Reset synthesis phases directly to analysis phases to preserve transient attack sharpness
          synthPhiL = phiL;
          synthPhiR = phiR;
          transientCooldown = 3;
        } else {
          propagatePhaseLockedChannel(magL, phiL, prevPhiL, synthPhiL, ha, peaks);
          propagatePhaseLockedChannel(magR, phiR, prevPhiR, synthPhiR, ha, peaks);
        }
      }

      prevMagL = magL;
      prevMagR = magR;
      prevPhiL = phiL;
      prevPhiR = phiR;

      // 4. Reconstruct conjugate-symmetric complex spectra
      rebuildSpectrum(magL, synthPhiL, fftL);
      rebuildSpectrum(magR, synthPhiR, fftR);

      // 5. Inverse FFT + synthesis Hann window overlap-add (75% overlap COLA scale = 2/3)
      fftRadix2(fftL, true);
      fftRadix2(fftR, true);
      for (size_t n = 0; n < kFftSize; ++n) {
        const double sw = window_[n] * kColaScale;
        accumL[sStart + n] += fftL[n].real() * sw;
        accumR[sStart + n] += fftR[n].real() * sw;
      }
    }

    for (size_t i = 0; i < reqFrames; ++i) {
      const double sL = accumL[kOutOffset + i];
      const double sR = accumR[kOutOffset + i];
      outL[i] = std::isfinite(sL) ? static_cast<float>(sL) : 0.0f;
      outR[i] = std::isfinite(sR) ? static_cast<float>(sR) : 0.0f;
    }

    if (outWritten) {
      *outWritten = reqFrames;
    }
    return 0;
  }

private:
  static constexpr double kTwoPi = 6.28318530717958647692528676655900576;
  static constexpr double kColaScale = 2.0 / 3.0;

  [[nodiscard]] static double wrapPi(double angle) noexcept {
    return angle - kTwoPi * std::nearbyint(angle / kTwoPi);
  }

  [[nodiscard]] static double sampleLinear(const float* buf, size_t len, double pos) noexcept {
    if (pos < 0.0 || pos >= static_cast<double>(len)) {
      return 0.0;
    }
    const size_t i0 = static_cast<size_t>(pos);
    const double frac = pos - static_cast<double>(i0);
    const float v0f = buf[i0];
    const double v0 = std::isfinite(v0f) ? static_cast<double>(v0f) : 0.0;
    if (i0 + 1 >= len) {
      return v0 * (1.0 - frac);
    }
    const float v1f = buf[i0 + 1];
    const double v1 = std::isfinite(v1f) ? static_cast<double>(v1f) : 0.0;
    return v0 + frac * (v1 - v0);
  }

  static void propagatePhaseLockedChannel(const std::array<double, kBins>& mag,
                                          const std::array<double, kBins>& phi,
                                          const std::array<double, kBins>& prevPhi,
                                          std::array<double, kBins>& synthPhi,
                                          double ha,
                                          std::vector<size_t>& peaks) {
    peaks.clear();
    for (size_t k = 0; k < kBins; ++k) {
      const bool geLeft = (k == 0) || (mag[k] >= mag[k - 1]);
      const bool gtRight = (k + 1 == kBins) || (mag[k] > mag[k + 1]);
      if (geLeft && gtRight && mag[k] > 1.0e-12) {
        peaks.push_back(k);
      }
    }

    if (peaks.empty()) {
      // Low-energy / flat spectrum fallback: standard per-bin phase propagation
      for (size_t k = 0; k < kBins; ++k) {
        const double omegaK = kTwoPi * static_cast<double>(k) / static_cast<double>(kFftSize);
        const double deltaPhi = wrapPi((phi[k] - prevPhi[k]) - omegaK * ha);
        const double trueFreq = omegaK + deltaPhi / ha;
        synthPhi[k] = wrapPi(synthPhi[k] + trueFreq * static_cast<double>(kHopSize));
      }
      return;
    }

    std::array<double, kBins> nextSynth{};
    for (size_t idx = 0; idx < peaks.size(); ++idx) {
      const size_t p = peaks[idx];
      const size_t regionStart = (idx == 0) ? 0 : ((peaks[idx - 1] + p) / 2 + 1);
      const size_t regionEnd = (idx + 1 == peaks.size()) ? kBins : ((p + peaks[idx + 1]) / 2 + 1);

      const double omegaP = kTwoPi * static_cast<double>(p) / static_cast<double>(kFftSize);
      const double deltaPhi = wrapPi((phi[p] - prevPhi[p]) - omegaP * ha);
      const double trueFreq = omegaP + deltaPhi / ha;
      const double peakSynth = wrapPi(synthPhi[p] + trueFreq * static_cast<double>(kHopSize));
      const double rotation = peakSynth - phi[p];

      for (size_t k = regionStart; k < regionEnd; ++k) {
        nextSynth[k] = wrapPi(phi[k] + rotation);
      }
    }
    synthPhi = nextSynth;
  }

  static void rebuildSpectrum(const std::array<double, kBins>& mag,
                              const std::array<double, kBins>& synthPhi,
                              std::array<std::complex<double>, kFftSize>& spec) noexcept {
    spec[0] = std::complex<double>(mag[0] * std::cos(synthPhi[0]), 0.0);
    spec[kFftSize / 2] =
        std::complex<double>(mag[kBins - 1] * std::cos(synthPhi[kBins - 1]), 0.0);
    for (size_t k = 1; k < kFftSize / 2; ++k) {
      const std::complex<double> val = std::polar(mag[k], synthPhi[k]);
      spec[k] = val;
      spec[kFftSize - k] = std::conj(val);
    }
  }

  static void fftRadix2(std::array<std::complex<double>, kFftSize>& a, bool inverse) noexcept {
    for (size_t i = 1, j = 0; i < kFftSize; ++i) {
      size_t bit = kFftSize >> 1;
      for (; j & bit; bit >>= 1) {
        j ^= bit;
      }
      j ^= bit;
      if (i < j) {
        std::swap(a[i], a[j]);
      }
    }

    for (size_t len = 2; len <= kFftSize; len <<= 1) {
      const double ang = (inverse ? kTwoPi : -kTwoPi) / static_cast<double>(len);
      const std::complex<double> wlen(std::cos(ang), std::sin(ang));
      for (size_t i = 0; i < kFftSize; i += len) {
        std::complex<double> w(1.0, 0.0);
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
      constexpr double kInvN = 1.0 / static_cast<double>(kFftSize);
      for (auto& c : a) {
        c *= kInvN;
      }
    }
  }

  std::array<double, kFftSize> window_{};
};

} // namespace dsplab
