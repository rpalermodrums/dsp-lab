use crate::svf::{SvfMode, TptSvf};

pub fn zero_phase_filtfilt(signal: &mut [f32], sample_rate: f64, cutoff_hz: f32, q: f32, mode: SvfMode) {
    if signal.is_empty() {
        return;
    }
    let mut filter = TptSvf::default();
    filter.prepare(sample_rate);
    filter.set_mode(mode);
    filter.set_params(cutoff_hz, q);

    for s in signal.iter_mut() {
        *s = filter.process_sample(*s);
    }
    filter.reset();
    for s in signal.iter_mut().rev() {
        *s = filter.process_sample(*s);
    }
}

pub fn normalize_stereo_peak(left: &mut [f32], right: &mut [f32], target_peak_db: f32) -> f32 {
    let peak = left
        .iter()
        .chain(right.iter())
        .fold(0.0_f32, |acc, &s| acc.max(s.abs()));
    if peak <= 1e-9 {
        return 1.0;
    }
    let target_linear = 10.0_f32.powf(target_peak_db / 20.0);
    let gain = target_linear / peak;
    for s in left.iter_mut() {
        *s *= gain;
    }
    for s in right.iter_mut() {
        *s *= gain;
    }
    gain
}
