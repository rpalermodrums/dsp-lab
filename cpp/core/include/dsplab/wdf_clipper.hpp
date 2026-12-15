#pragma once

#include <algorithm>
#include <cmath>

#include "dsplab/rt_attributes.hpp"

namespace dsplab {

/// Wave Digital Filter (WDF) passive RC lowpass + antiparallel silicon diode clipper.
/// Models a resistive voltage source (Vs, R) in parallel with a trapezoidal capacitor (C)
/// and an antiparallel Shockley diode pair at the root of a 3-port parallel adaptor.
/// Uses wave scattering with overflow-safe Newton-Raphson root resolution; passive,
/// unconditionally stable, denormal-safe, and allocation-free.
class WdfDiodeClipper {
public:
  void prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    updateCoefficients();
    reset();
  }

  void reset() noexcept {
    capState_ = 0.0;
  }

  void setDrive(float drive) noexcept {
    drive_ = std::clamp(drive, 0.1f, 24.0f);
  }

  void setCutoff(float cutoffHz) noexcept {
    cutoffHz_ = std::clamp(cutoffHz, 20.0f, static_cast<float>(sampleRate_ * 0.48));
    updateCoefficients();
  }

  [[nodiscard]] float processSample(float x) noexcept DSPLAB_NONBLOCKING {
    // 1. Incident waves into 3-port parallel adaptor:
    //    port 1: resistive voltage source (a1 = Vs), port 2: capacitor (a2 = capState_)
    const double a1 = static_cast<double>(x) * static_cast<double>(drive_);
    const double a2 = capState_;

    // 2. Wave incident on the antiparallel diode pair at the root port (a_d = b3)
    const double aDiode = alpha1_ * a1 + alpha2_ * a2;

    // 3. Solve antiparallel Shockley diode root:
    //    f(v) = v + 2 * Rp * Is * sinh(v / mu) - aDiode = 0
    //    Exploit odd symmetry: solve for v >= 0 on A = |aDiode|, then restore sign.
    const double absA = std::fabs(aDiode);
    double v = 0.0;
    if (absA > 1.0e-12) {
      const double c = 2.0 * rp_ * kIs;
      // Overflow-safe initial guess: in linear regime v ~ absA; in clipping regime
      // v ~ mu * ln(absA / (Rp * Is)), always bounded well below ~1.5 V.
      if (absA <= 0.1) {
        v = absA;
      } else {
        v = std::min(absA, kMu * std::log(1.0 + absA / (rp_ * kIs)));
      }

      // 6 damped/clamped Newton-Raphson iterations converge quadratically to machine precision
      // because f(v) is strictly increasing and convex for v >= 0.
      for (int iter = 0; iter < 6; ++iter) {
        const double arg = std::clamp(v / kMu, 0.0, 40.0);
        const double sh = std::sinh(arg);
        const double ch = std::cosh(arg);
        const double f = v + c * sh - absA;
        const double df = 1.0 + (c / kMu) * ch;
        const double step = f / df;
        v = std::clamp(v - step, 0.0, absA);
        if (std::fabs(step) < 1.0e-10) break;
      }
    }

    const double vSigned = (aDiode >= 0.0) ? v : -v;

    // 4. Parallel adaptor scattering back into capacitor (port 2):
    //    Shared node voltage v_p = (aDiode + bDiode) / 2 = vSigned, so b2 = 2 * vSigned - a2.
    capState_ = flushDenormal(2.0 * vSigned - a2);

    return static_cast<float>(vSigned);
  }

private:
  static constexpr double kPi = 3.14159265358979323846;
  static constexpr double kR = 2200.0;       // Series resistor (Ohms)
  static constexpr double kIs = 2.52e-9;     // Silicon diode saturation current (A)
  static constexpr double kEta = 1.68;       // Emission coefficient
  static constexpr double kVt = 0.02585;     // Thermal voltage at ~300 K (V)
  static constexpr double kMu = kEta * kVt;  // Effective thermal voltage (~0.04343 V)

  static double flushDenormal(double x) noexcept {
    return (std::fabs(x) < 1.0e-20) ? 0.0 : x;
  }

  void updateCoefficients() noexcept {
    // Prewarped bilinear/trapezoidal RC port conductances:
    // G1 = 1 / R, G2 = 2 * fs * C = G1 / tan(pi * fc / fs)
    const double g = std::tan(kPi * static_cast<double>(cutoffHz_) / sampleRate_);
    const double g1 = 1.0 / kR;
    const double g2 = g1 / std::max(g, 1.0e-6);
    const double gp = g1 + g2;
    rp_ = 1.0 / gp;
    alpha1_ = g1 / gp;
    alpha2_ = g2 / gp;
  }

  double sampleRate_ = 48000.0;
  float drive_ = 1.0f;
  float cutoffHz_ = 4000.0f;

  double rp_ = 500.0;
  double alpha1_ = 0.2;
  double alpha2_ = 0.8;
  double capState_ = 0.0;
};

} // namespace dsplab
