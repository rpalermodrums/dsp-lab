use std::f64::consts::PI;

/// Wave Digital Filter (WDF) passive RC lowpass + antiparallel silicon diode clipper.
///
/// Circuit model:
/// - Resistive voltage source `(V_s = input * drive, R_s = 2200 Ohm)`
/// - Shunt capacitor `C = 1 / (2 * pi * f_c * R_s)` discretized via trapezoidal rule
///   (`R_c = 1 / (2 * f_s * C)`)
/// - 3-port parallel adaptor coupling `(R_s, R_c)` to the nonlinear antiparallel
///   silicon diode pair (`1N4148`: `I_s = 2.52 nA`, `eta * V_t = 45.3 mV`).
///
/// Real-time safe: zero heap allocations, denormal-flushed state, strictly odd-symmetric.
#[derive(Clone, Debug)]
pub struct WdfDiodeClipper {
    sample_rate: f64,
    drive: f32,
    cutoff_hz: f32,
    // Parallel adaptor port-conductance weights (gamma_1 + gamma_2 == 1.0)
    gamma_r: f64,
    gamma_c: f64,
    // Port resistance seen by the antiparallel diode pair: R_p = 1 / (G_1 + G_2)
    r_p: f64,
    // Capacitor wave state a_c[n] = b_c[n - 1]
    cap_state: f64,
}

// 1N4148 silicon diode parameters
const R_SOURCE: f64 = 2200.0;
const DIODE_IS: f64 = 2.52e-9;
const DIODE_VT: f64 = 0.0453; // eta * V_t (~1.752 * 25.85 mV)

impl Default for WdfDiodeClipper {
    fn default() -> Self {
        let mut s = Self {
            sample_rate: 48_000.0,
            drive: 1.0,
            cutoff_hz: 5_000.0,
            gamma_r: 0.5,
            gamma_c: 0.5,
            r_p: R_SOURCE * 0.5,
            cap_state: 0.0,
        };
        s.update_coefficients();
        s
    }
}

impl WdfDiodeClipper {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 {
            sample_rate
        } else {
            48_000.0
        };
        self.cutoff_hz = self
            .cutoff_hz
            .clamp(20.0, (self.sample_rate * 0.45) as f32);
        self.update_coefficients();
        self.reset();
    }

    pub fn reset(&mut self) {
        self.cap_state = 0.0;
    }

    /// Sets input drive gain (clamped to `[0.0, 50.0]`).
    #[inline]
    pub fn set_drive(&mut self, drive: f32) {
        self.drive = drive.clamp(0.0, 50.0);
    }

    /// Sets the passive RC lowpass corner frequency in Hz.
    #[inline]
    pub fn set_cutoff(&mut self, cutoff_hz: f32) {
        self.cutoff_hz = cutoff_hz.clamp(20.0, (self.sample_rate * 0.45) as f32);
        self.update_coefficients();
    }

    #[inline]
    fn update_coefficients(&mut self) {
        // C = 1 / (2 * pi * f_c * R_s) => R_c = 1 / (2 * f_s * C) = (pi * f_c / f_s) * R_s
        let r_c = (PI * self.cutoff_hz as f64 / self.sample_rate) * R_SOURCE;
        let g_r = 1.0 / R_SOURCE;
        let g_c = 1.0 / r_c.max(1.0e-9);
        let g_p = g_r + g_c;
        self.gamma_r = g_r / g_p;
        self.gamma_c = g_c / g_p;
        self.r_p = 1.0 / g_p;
    }

    #[inline]
    fn flush_denormal(x: f64) -> f64 {
        if x.abs() < 1.0e-20 {
            0.0
        } else {
            x
        }
    }

    /// Solves `v + 2 * R_p * I_s * sinh(v / V_t) = a` for `a >= 0` using a
    /// Wright-Omega initial guess followed by 3 Newton-Raphson iterations.
    #[inline]
    fn solve_diode_voltage(a: f64, r_p: f64) -> f64 {
        if a <= 1.0e-15 {
            return 0.0;
        }
        let alpha = 2.0 * r_p * DIODE_IS;

        // Initial guess: linear regime for small incident wave, Wright-Omega for diode conduction
        let mut v = if a <= 0.35 {
            a / (1.0 + alpha / DIODE_VT)
        } else {
            let x = (r_p * DIODE_IS / DIODE_VT).ln() + a / DIODE_VT;
            let mut w = if x > 20.0 {
                x - x.ln()
            } else {
                (1.0 + x.exp()).ln()
            };
            // Two Newton steps on w + ln(w) = x (Wright Omega)
            if w > 1.0e-12 {
                for _ in 0..2 {
                    let r = x - w - w.ln();
                    w += r * w / (1.0 + w);
                }
            }
            (a - DIODE_VT * w).clamp(0.0, a)
        };

        // Refine exact antiparallel sinh equation with 3 Newton-Raphson iterations
        for _ in 0..3 {
            let u = (v / DIODE_VT).min(40.0);
            let f = v + alpha * u.sinh() - a;
            let df = 1.0 + (alpha / DIODE_VT) * u.cosh();
            v = (v - f / df).clamp(0.0, a);
        }
        v
    }

    #[inline]
    pub fn process_sample(&mut self, input: f32) -> f32 {
        let a_r = input as f64 * self.drive as f64;
        let a_c = self.cap_state;

        // Incident wave entering the antiparallel diode pair from the parallel adaptor
        let a_d = self.gamma_r * a_r + self.gamma_c * a_c;

        // Solve diode node voltage (odd-symmetric in a_d)
        let v_mag = Self::solve_diode_voltage(a_d.abs(), self.r_p);
        let v = if a_d < 0.0 { -v_mag } else { v_mag };

        // Reflected wave back into the capacitor port: b_c = 2*v - a_c
        self.cap_state = Self::flush_denormal(2.0 * v - a_c);

        v as f32
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::f32::consts::TAU;

    #[test]
    fn wdf_small_signal_unity_dc_gain() {
        let mut wdf = WdfDiodeClipper::new();
        wdf.prepare(48_000.0);
        wdf.set_drive(1.0);
        wdf.set_cutoff(2_000.0);

        // Small DC input well below diode knee (~0.5V) should pass with ~unity gain
        let amp = 0.01_f32;
        let mut y = 0.0_f32;
        for _ in 0..1024 {
            y = wdf.process_sample(amp);
            assert!(y.is_finite());
        }
        assert!(
            (y - amp).abs() < 1e-4,
            "expected small-signal DC gain ~1.0, got y={y} for amp={amp}"
        );
    }

    #[test]
    fn wdf_clips_large_signal_and_preserves_odd_symmetry() {
        let mut pos = WdfDiodeClipper::new();
        let mut neg = WdfDiodeClipper::new();
        pos.prepare(48_000.0);
        neg.prepare(48_000.0);
        pos.set_drive(12.0);
        neg.set_drive(12.0);
        pos.set_cutoff(6_000.0);
        neg.set_cutoff(6_000.0);

        let mut peak = 0.0_f32;
        for i in 0..2048 {
            let x = (TAU * 440.0 * i as f32 / 48_000.0).sin();
            let yp = pos.process_sample(x);
            let yn = neg.process_sample(-x);
            assert!(yp.is_finite() && yn.is_finite());
            assert!(
                (yp + yn).abs() < 1e-5,
                "odd symmetry violated at sample {i}: yp={yp}, yn={yn}"
            );
            peak = peak.max(yp.abs());
        }
        // Silicon diode pair clips well below the driven 12V source
        assert!(
            peak > 0.3 && peak < 1.2,
            "expected soft silicon diode clipping in (0.3, 1.2), got peak={peak}"
        );
    }

    #[test]
    fn wdf_cutoff_attenuates_high_frequencies() {
        let measure_rms = |cutoff: f32| -> f32 {
            let mut wdf = WdfDiodeClipper::new();
            wdf.prepare(48_000.0);
            wdf.set_drive(1.0);
            wdf.set_cutoff(cutoff);
            let mut sum_sq = 0.0_f64;
            let n = 2048;
            for i in 0..n {
                let x = 0.05 * (TAU * 8_000.0 * i as f32 / 48_000.0).sin();
                let y = wdf.process_sample(x);
                if i >= 256 {
                    sum_sq += (y as f64) * (y as f64);
                }
            }
            (sum_sq / (n - 256) as f64).sqrt() as f32
        };

        let rms_low_cut = measure_rms(500.0);
        let rms_high_cut = measure_rms(16_000.0);
        assert!(
            rms_low_cut < rms_high_cut * 0.25,
            "expected 500Hz cutoff to attenuate 8kHz tone: low={rms_low_cut}, high={rms_high_cut}"
        );
    }
}
