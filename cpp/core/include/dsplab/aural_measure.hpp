#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "dsplab/offline_ops.hpp"
#include "dsplab/sinc_resampler.hpp"
#include "dsplab/svf.hpp"

namespace dsplab {

struct AuralMetrics {
  double integratedLufs = -120.0;
  double maxMomentaryLufs = -120.0;
  double maxShortTermLufs = -120.0;
  double truePeakDbtp = -120.0;
  size_t truePeakFrame = 0;
  double spectralCentroidHz = 0.0;
  double meanSpectralFlux = 0.0;
  size_t analyzedStartFrame = 0;
  size_t analyzedEndFrame = 0;
};

namespace detail {

struct KWeightBiquad {
  double b0 = 1.0;
  double b1 = 0.0;
  double b2 = 0.0;
  double a1 = 0.0;
  double a2 = 0.0;
  double z1 = 0.0;
  double z2 = 0.0;

  [[nodiscard]] double process(double x) noexcept {
    const double y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }
};

/// Stage 1 ITU-R BS.1770-4 pre-filter high-shelf (`f0=1681.97445 Hz, G=+3.99984 dB, Q=0.707175`),
/// retuned for arbitrary sampleRate via exact bilinear transform (reproduces 48 kHz Table 1 to 14 digits).
[[nodiscard]] inline KWeightBiquad makeKWeightStage1Shelf(double sampleRate) noexcept {
  constexpr double kPi = 3.14159265358979323846264338327950288;
  constexpr double kF0 = 1681.974450955533;
  constexpr double kGainDb = 3.999843853973347;
  constexpr double kQ = 0.7071752369554196;

  const double fClamped = std::min(kF0, sampleRate * 0.45);
  const double k = std::tan(kPi * fClamped / sampleRate);
  const double k2 = k * k;
  const double vh = std::pow(10.0, kGainDb / 20.0);
  const double vb = std::pow(vh, 0.4996667741545416);
  const double a0 = 1.0 + k / kQ + k2;

  KWeightBiquad bq;
  bq.b0 = (vh + vb * k / kQ + k2) / a0;
  bq.b1 = 2.0 * (k2 - vh) / a0;
  bq.b2 = (vh - vb * k / kQ + k2) / a0;
  bq.a1 = 2.0 * (k2 - 1.0) / a0;
  bq.a2 = (1.0 - k / kQ + k2) / a0;
  return bq;
}

/// Stage 2 ITU-R BS.1770-4 RLB high-pass (`f0=38.13547 Hz, Q=0.500327`),
/// retuned for arbitrary sampleRate via bilinear transform.
[[nodiscard]] inline KWeightBiquad makeKWeightStage2Highpass(double sampleRate) noexcept {
  constexpr double kPi = 3.14159265358979323846264338327950288;
  constexpr double kF0 = 38.13547087602444;
  constexpr double kQ = 0.5003270373238773;

  const double fClamped = std::min(kF0, sampleRate * 0.45);
  const double k = std::tan(kPi * fClamped / sampleRate);
  const double k2 = k * k;
  const double a0 = 1.0 + k / kQ + k2;

  KWeightBiquad bq;
  bq.b0 = 1.0 / a0;
  bq.b1 = -2.0 / a0;
  bq.b2 = 1.0 / a0;
  bq.a1 = 2.0 * (k2 - 1.0) / a0;
  bq.a2 = (1.0 - k / kQ + k2) / a0;
  return bq;
}

[[nodiscard]] inline double energyToLufs(double meanSqSum) noexcept {
  if (!(meanSqSum > 1.0e-12) || !std::isfinite(meanSqSum)) {
    return -120.0;
  }
  return -0.691 + 10.0 * std::log10(meanSqSum);
}

inline void fft512(std::array<std::complex<double>, 512>& a) noexcept {
  constexpr size_t kN = 512;
  constexpr double kTwoPi = 6.28318530717958647692528676655900576;

  for (size_t i = 1, j = 0; i < kN; ++i) {
    size_t bit = kN >> 1;
    for (; j & bit; bit >>= 1) {
      j ^= bit;
    }
    j ^= bit;
    if (i < j) {
      std::swap(a[i], a[j]);
    }
  }

  for (size_t len = 2; len <= kN; len <<= 1) {
    const double ang = -kTwoPi / static_cast<double>(len);
    const std::complex<double> wlen(std::cos(ang), std::sin(ang));
    for (size_t i = 0; i < kN; i += len) {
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
}

/// 4x polyphase 12-tap Kaiser-windowed sinc table for inter-sample True-Peak detection.
struct TruePeak4xTable {
  static constexpr size_t kPhases = 4;
  static constexpr size_t kTaps = 12;
  static constexpr size_t kHalfTaps = kTaps / 2; // 6

  std::array<std::array<double, kTaps>, kPhases> coeffs{};

  TruePeak4xTable() noexcept {
    constexpr double kPi = 3.14159265358979323846264338327950288;
    constexpr double kBeta = 5.0;
    const double invI0 = 1.0 / KaiserSincResampler::besselI0(kBeta);

    // Phase 0 corresponds to exact input sample at t = kHalfTaps - 1 (index 5)
    coeffs[0].fill(0.0);
    coeffs[0][kHalfTaps - 1] = 1.0;

    for (size_t p = 1; p < kPhases; ++p) {
      const double frac = static_cast<double>(p) / static_cast<double>(kPhases);
      double sum = 0.0;
      for (size_t t = 0; t < kTaps; ++t) {
        const double d = (static_cast<double>(kHalfTaps - 1) - static_cast<double>(t)) + frac;
        const double norm = d / static_cast<double>(kHalfTaps);
        const double rad2 = 1.0 - norm * norm;
        const double w = (rad2 > 0.0) ? (KaiserSincResampler::besselI0(kBeta * std::sqrt(rad2)) * invI0) : 0.0;
        const double s = (std::abs(d) < 1.0e-12) ? 1.0 : (std::sin(kPi * d) / (kPi * d));
        const double c = s * w;
        coeffs[p][t] = c;
        sum += c;
      }
      if (std::abs(sum) > 1.0e-15) {
        const double invSum = 1.0 / sum;
        for (size_t t = 0; t < kTaps; ++t) {
          coeffs[p][t] *= invSum;
        }
      }
    }
  }
};

} // namespace detail

/// Measure AURAL metrics (`dsplab_aural_measure/v1` — measurement evidence only) over
/// the exact half-open slice `[startFrame, endFrame)`.
inline int32_t measureAuralStereo(const float* inL, const float* inR, size_t totalFrames,
                                  size_t startFrame, size_t endFrame, double sampleRate,
                                  AuralMetrics& outMetrics) {
  if (!inL || !inR || totalFrames == 0 || startFrame >= endFrame || endFrame > totalFrames ||
      !(sampleRate > 0.0) || !std::isfinite(sampleRate)) {
    return -1;
  }

  const size_t sliceLen = endFrame - startFrame;
  const float* sliceL = inL + startFrame;
  const float* sliceR = inR + startFrame;

  // 1. ITU-R BS.1770-4 Two-Stage K-Weighting + Prefix Energy Sum
  detail::KWeightBiquad shelfL = detail::makeKWeightStage1Shelf(sampleRate);
  detail::KWeightBiquad shelfR = shelfL;
  detail::KWeightBiquad rlbL = detail::makeKWeightStage2Highpass(sampleRate);
  detail::KWeightBiquad rlbR = rlbL;

  std::vector<double> prefixSq(sliceLen + 1, 0.0);
  for (size_t i = 0; i < sliceLen; ++i) {
    const double xL = std::isfinite(sliceL[i]) ? static_cast<double>(sliceL[i]) : 0.0;
    const double xR = std::isfinite(sliceR[i]) ? static_cast<double>(sliceR[i]) : 0.0;
    const double yL = rlbL.process(shelfL.process(xL));
    const double yR = rlbR.process(shelfR.process(xR));
    prefixSq[i + 1] = prefixSq[i] + (yL * yL + yR * yR);
  }

  const size_t momWin = std::max<size_t>(1, static_cast<size_t>(std::llround(0.400 * sampleRate)));
  const size_t stWin = std::max<size_t>(1, static_cast<size_t>(std::llround(3.000 * sampleRate)));
  const size_t hop = std::max<size_t>(1, static_cast<size_t>(std::llround(0.100 * sampleRate)));

  std::vector<double> momEnergies;
  double maxMomentary = -120.0;
  if (sliceLen >= momWin) {
    momEnergies.reserve((sliceLen - momWin) / hop + 1);
    for (size_t pos = 0; pos + momWin <= sliceLen; pos += hop) {
      const double z = (prefixSq[pos + momWin] - prefixSq[pos]) / static_cast<double>(momWin);
      momEnergies.push_back(z);
      maxMomentary = std::max(maxMomentary, detail::energyToLufs(z));
    }
  } else {
    const double z = prefixSq[sliceLen] / static_cast<double>(sliceLen);
    momEnergies.push_back(z);
    maxMomentary = detail::energyToLufs(z);
  }

  double maxShortTerm = -120.0;
  if (sliceLen >= stWin) {
    for (size_t pos = 0; pos + stWin <= sliceLen; pos += hop) {
      const double z = (prefixSq[pos + stWin] - prefixSq[pos]) / static_cast<double>(stWin);
      maxShortTerm = std::max(maxShortTerm, detail::energyToLufs(z));
    }
  } else {
    maxShortTerm = detail::energyToLufs(prefixSq[sliceLen] / static_cast<double>(sliceLen));
  }

  // BS.1770-4 two-stage gating: Stage 1 absolute (-70 LUFS), Stage 2 relative (-10 LU)
  const double zAbsGate = std::pow(10.0, (-70.0 + 0.691) / 10.0);
  double sumAbs = 0.0;
  size_t countAbs = 0;
  for (double z : momEnergies) {
    if (z > zAbsGate) {
      sumAbs += z;
      ++countAbs;
    }
  }

  double integratedLufs = -120.0;
  if (countAbs > 0) {
    const double meanAbs = sumAbs / static_cast<double>(countAbs);
    const double zRelGate = meanAbs * 0.1; // exact -10 LU relative threshold
    double sumRel = 0.0;
    size_t countRel = 0;
    for (double z : momEnergies) {
      if (z > zAbsGate && z > zRelGate) {
        sumRel += z;
        ++countRel;
      }
    }
    if (countRel > 0) {
      integratedLufs = detail::energyToLufs(sumRel / static_cast<double>(countRel));
    }
  }

  // 2. 4x Polyphase FIR Inter-Sample True-Peak Detector
  static const detail::TruePeak4xTable kTpTable{};
  double maxAbs4x = 0.0;
  size_t truePeakFrame = startFrame;

  constexpr int64_t kTpOffset = static_cast<int64_t>(detail::TruePeak4xTable::kHalfTaps) - 1; // 5
  for (size_t i = 0; i < sliceLen; ++i) {
    const double sL0 = std::isfinite(sliceL[i]) ? std::abs(static_cast<double>(sliceL[i])) : 0.0;
    const double sR0 = std::isfinite(sliceR[i]) ? std::abs(static_cast<double>(sliceR[i])) : 0.0;
    double frameMax = std::max(sL0, sR0);

    const int64_t base = static_cast<int64_t>(i) - kTpOffset;
    for (size_t p = 1; p < detail::TruePeak4xTable::kPhases; ++p) {
      const auto& hRow = kTpTable.coeffs[p];
      double accL = 0.0;
      double accR = 0.0;
      for (size_t t = 0; t < detail::TruePeak4xTable::kTaps; ++t) {
        const int64_t k = base + static_cast<int64_t>(t);
        if (k >= 0 && static_cast<size_t>(k) < sliceLen) {
          const float vL = sliceL[static_cast<size_t>(k)];
          const float vR = sliceR[static_cast<size_t>(k)];
          if (std::isfinite(vL)) accL += hRow[t] * static_cast<double>(vL);
          if (std::isfinite(vR)) accR += hRow[t] * static_cast<double>(vR);
        }
      }
      frameMax = std::max({frameMax, std::abs(accL), std::abs(accR)});
    }

    if (frameMax > maxAbs4x) {
      maxAbs4x = frameMax;
      truePeakFrame = startFrame + i;
    }
  }
  const double truePeakDbtp = (maxAbs4x > 1.0e-12) ? (20.0 * std::log10(maxAbs4x)) : -120.0;

  // 3. 512-pt Hann STFT (hop 256) Spectral Centroid & Half-Wave Rectified L2 Spectral Flux
  constexpr size_t kStftN = 512;
  constexpr size_t kStftHop = 256;
  constexpr size_t kStftBins = kStftN / 2 + 1;
  constexpr double kTwoPi = 6.28318530717958647692528676655900576;

  std::array<double, kStftN> hann{};
  for (size_t n = 0; n < kStftN; ++n) {
    hann[n] = 0.5 * (1.0 - std::cos(kTwoPi * static_cast<double>(n) / static_cast<double>(kStftN)));
  }

  std::array<std::complex<double>, kStftN> fftL{};
  std::array<std::complex<double>, kStftN> fftR{};
  std::array<double, kStftBins> prevMag{};

  double weightedFreqSum = 0.0;
  double totalPowerSum = 0.0;
  double fluxSum = 0.0;
  size_t fluxCount = 0;

  const size_t numStftFrames = (sliceLen >= kStftN) ? ((sliceLen - kStftN) / kStftHop + 1) : 1;
  for (size_t f = 0; f < numStftFrames; ++f) {
    const size_t frameStart = f * kStftHop;
    for (size_t n = 0; n < kStftN; ++n) {
      const size_t idx = frameStart + n;
      double xL = 0.0;
      double xR = 0.0;
      if (idx < sliceLen) {
        if (std::isfinite(sliceL[idx])) xL = static_cast<double>(sliceL[idx]);
        if (std::isfinite(sliceR[idx])) xR = static_cast<double>(sliceR[idx]);
      }
      fftL[n] = std::complex<double>(xL * hann[n], 0.0);
      fftR[n] = std::complex<double>(xR * hann[n], 0.0);
    }

    detail::fft512(fftL);
    detail::fft512(fftR);

    double hopDiffSq = 0.0;
    for (size_t k = 0; k < kStftBins; ++k) {
      const double pwr = std::norm(fftL[k]) + std::norm(fftR[k]);
      const double mag = std::sqrt(0.5 * pwr);
      const double freqHz = static_cast<double>(k) * sampleRate / static_cast<double>(kStftN);

      weightedFreqSum += pwr * freqHz;
      totalPowerSum += pwr;

      if (f > 0) {
        const double diff = mag - prevMag[k];
        if (diff > 0.0) {
          hopDiffSq += diff * diff;
        }
      }
      prevMag[k] = mag;
    }

    if (f > 0) {
      fluxSum += std::sqrt(hopDiffSq);
      ++fluxCount;
    }
  }

  outMetrics.integratedLufs = integratedLufs;
  outMetrics.maxMomentaryLufs = maxMomentary;
  outMetrics.maxShortTermLufs = maxShortTerm;
  outMetrics.truePeakDbtp = truePeakDbtp;
  outMetrics.truePeakFrame = truePeakFrame;
  outMetrics.spectralCentroidHz = (totalPowerSum > 1.0e-18) ? (weightedFreqSum / totalPowerSum) : 0.0;
  outMetrics.meanSpectralFlux = (fluxCount > 0) ? (fluxSum / static_cast<double>(fluxCount)) : 0.0;
  outMetrics.analyzedStartFrame = startFrame;
  outMetrics.analyzedEndFrame = endFrame;
  return 0;
}

/// Zero-phase Mid-Side stem isolator & forward-backward SVF EQ (`dsplab_stem_eq/v1`).
inline int32_t stemEqMidSide(const float* inL, const float* inR, size_t numFrames,
                             double sampleRate, float hpHz, float lpHz,
                             float midGain, float sideGain,
                             float* outL, float* outR) {
  if (!(sampleRate > 0.0) || !std::isfinite(sampleRate) ||
      !std::isfinite(hpHz) || !std::isfinite(lpHz) ||
      !std::isfinite(midGain) || !std::isfinite(sideGain)) {
    return -1;
  }
  if (numFrames == 0) {
    return 0;
  }
  if (!inL || !inR || !outL || !outR) {
    return -1;
  }

  std::vector<float> mid(numFrames);
  std::vector<float> side(numFrames);
  for (size_t i = 0; i < numFrames; ++i) {
    const float l = std::isfinite(inL[i]) ? inL[i] : 0.0f;
    const float r = std::isfinite(inR[i]) ? inR[i] : 0.0f;
    mid[i] = 0.5f * (l + r);
    side[i] = 0.5f * (l - r);
  }

  constexpr float kButterworthQ = 0.70710678f;
  const float maxCutoff = static_cast<float>(sampleRate * 0.48);

  if (hpHz > 20.0f) {
    zeroPhaseFiltFilt(mid, sampleRate, hpHz, kButterworthQ, SvfMode::Highpass);
    zeroPhaseFiltFilt(side, sampleRate, hpHz, kButterworthQ, SvfMode::Highpass);
  }
  if (lpHz > 20.0f && lpHz < maxCutoff) {
    zeroPhaseFiltFilt(mid, sampleRate, lpHz, kButterworthQ, SvfMode::Lowpass);
    zeroPhaseFiltFilt(side, sampleRate, lpHz, kButterworthQ, SvfMode::Lowpass);
  }

  for (size_t i = 0; i < numFrames; ++i) {
    const float m = mid[i] * midGain;
    const float s = side[i] * sideGain;
    outL[i] = m + s;
    outR[i] = m - s;
  }
  return 0;
}

} // namespace dsplab
