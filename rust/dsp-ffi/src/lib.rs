use std::slice;

use dsp_core::{
    aural_measure_stereo, pvoc_output_frames, pvoc_time_stretch_stereo, sinc_output_frames,
    sinc_resample_stereo, stem_eq_mid_side, DspEffectProcessor, FilterType, PolySynth,
    SampleZoneEngine, Waveform,
};

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DspLabAuralMetrics {
    pub integrated_lufs: f64,
    pub max_momentary_lufs: f64,
    pub max_short_term_lufs: f64,
    pub true_peak_dbtp: f64,
    pub true_peak_frame: usize,
    pub spectral_centroid_hz: f64,
    pub mean_spectral_flux: f64,
    pub analyzed_start_frame: usize,
    pub analyzed_end_frame: usize,
}

#[repr(C)]
pub struct DspLabSynth {
    inner: PolySynth,
}

#[repr(C)]
pub struct DspLabFx {
    inner: DspEffectProcessor,
}

#[repr(C)]
pub struct DspLabSampler {
    inner: SampleZoneEngine,
}

// ============================================================================
// PolySynth C ABI
// ============================================================================

#[no_mangle]
pub extern "C" fn dsplab_synth_create(sample_rate: f64, max_block_size: usize) -> *mut DspLabSynth {
    let mut inner = PolySynth::new();
    inner.prepare(sample_rate, max_block_size);
    Box::into_raw(Box::new(DspLabSynth { inner }))
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_destroy(synth: *mut DspLabSynth) {
    if !synth.is_null() {
        drop(Box::from_raw(synth));
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_reset(synth: *mut DspLabSynth) {
    if let Some(s) = synth.as_mut() {
        s.inner.reset();
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_set_sustain(synth: *mut DspLabSynth, pedal_down: i32) {
    if let Some(s) = synth.as_mut() {
        s.inner.set_sustain_pedal(pedal_down != 0);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_panic(synth: *mut DspLabSynth) {
    if let Some(s) = synth.as_mut() {
        s.inner.panic();
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_seek_flush(synth: *mut DspLabSynth) {
    if let Some(s) = synth.as_mut() {
        s.inner.seek_flush();
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_note_on(
    synth: *mut DspLabSynth,
    midi_note: i32,
    velocity: f32,
) {
    if let Some(s) = synth.as_mut() {
        s.inner.note_on(midi_note, velocity);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_note_off(synth: *mut DspLabSynth, midi_note: i32) {
    if let Some(s) = synth.as_mut() {
        s.inner.note_off(midi_note);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_set_note_expression(
    synth: *mut DspLabSynth,
    midi_note: i32,
    pitch_bend_semis: f32,
    timbre: f32,
    pressure: f32,
) {
    if let Some(s) = synth.as_mut() {
        s.inner
            .set_note_expression(midi_note, pitch_bend_semis, timbre, pressure);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_set_param(synth: *mut DspLabSynth, param: u32, value: f32) {
    if let Some(s) = synth.as_mut() {
        let mut p = s.inner.params();
        match param {
            0 => p.waveform = Waveform::from(value as u8),
            1 => p.cutoff_hz = value,
            2 => p.resonance_q = value,
            3 => p.attack_sec = value,
            4 => p.decay_sec = value,
            5 => p.sustain_level = value,
            6 => p.release_sec = value,
            7 => p.delay_time_sec = value,
            8 => p.delay_feedback = value,
            9 => p.delay_mix = value,
            10 => p.master_gain = value,
            11 => p.filter_env_amount = value,
            12 => p.lfo_rate_hz = value,
            13 => p.lfo_depth = value,
            14 => p.drive = value,
            15 => p.filter_type = FilterType::from(value as u8),
            16 => p.unison_voices = (value.round() as i32).clamp(1, 7) as u8,
            17 => p.unison_detune_cents = value.clamp(0.0, 50.0),
            _ => {}
        }
        s.inner.set_params(p);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_process(
    synth: *mut DspLabSynth,
    out_l: *mut f32,
    out_r: *mut f32,
    num_frames: usize,
) {
    if let Some(s) = synth.as_mut() {
        if !out_l.is_null() && !out_r.is_null() && out_l != out_r && num_frames > 0 {
            let l = slice::from_raw_parts_mut(out_l, num_frames);
            let r = slice::from_raw_parts_mut(out_r, num_frames);
            s.inner.process(l, r);
        }
    }
}

// ============================================================================
// 2-in / 2-out Stereo FX Suite C ABI
// ============================================================================

#[no_mangle]
pub extern "C" fn dsplab_fx_create(sample_rate: f64, max_block_size: usize) -> *mut DspLabFx {
    let mut inner = DspEffectProcessor::new();
    inner.prepare(sample_rate, max_block_size);
    Box::into_raw(Box::new(DspLabFx { inner }))
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_fx_destroy(fx: *mut DspLabFx) {
    if !fx.is_null() {
        drop(Box::from_raw(fx));
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_fx_reset(fx: *mut DspLabFx) {
    if let Some(f) = fx.as_mut() {
        f.inner.reset();
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_fx_set_param(fx: *mut DspLabFx, param_id: u32, value: f32) {
    if let Some(f) = fx.as_mut() {
        f.inner.set_param(param_id, value);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_fx_latency_samples(fx: *const DspLabFx) -> usize {
    if let Some(f) = fx.as_ref() {
        f.inner.latency_samples()
    } else {
        0
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_fx_tail_samples(fx: *const DspLabFx) -> usize {
    if let Some(f) = fx.as_ref() {
        f.inner.tail_samples()
    } else {
        0
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_fx_process(
    fx: *mut DspLabFx,
    in_l: *const f32,
    in_r: *const f32,
    out_l: *mut f32,
    out_r: *mut f32,
    num_frames: usize,
) {
    if let Some(f) = fx.as_mut() {
        if !in_l.is_null()
            && !in_r.is_null()
            && !out_l.is_null()
            && !out_r.is_null()
            && out_l != out_r
            && num_frames > 0
        {
            // Process per-frame through raw pointers so even in-place aliasing (in_l == out_l) is UB-free.
            for i in 0..num_frames {
                let il = *in_l.add(i);
                let ir = *in_r.add(i);
                let (ol, or) = f.inner.process_sample_stereo(il, ir);
                *out_l.add(i) = ol;
                *out_r.add(i) = or;
            }
        }
    }
}

// ============================================================================
// Sample-Zone Playback Engine C ABI
// ============================================================================

#[no_mangle]
pub extern "C" fn dsplab_sampler_create(
    sample_rate: f64,
    max_block_size: usize,
) -> *mut DspLabSampler {
    let mut inner = SampleZoneEngine::new();
    inner.prepare(sample_rate, max_block_size);
    Box::into_raw(Box::new(DspLabSampler { inner }))
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_sampler_destroy(s: *mut DspLabSampler) {
    if !s.is_null() {
        drop(Box::from_raw(s));
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_sampler_load_zone(
    s: *mut DspLabSampler,
    midi_key: i32,
    pcm_l: *const f32,
    pcm_r: *const f32,
    total_frames: usize,
    start_frame: usize,
    end_frame: usize,
    one_shot: i32,
    choke_group: i32,
    velocity_sensitivity: f32,
    fade_in_frames: usize,
    fade_out_frames: usize,
) -> i32 {
    let Some(sampler) = s.as_mut() else {
        return -1;
    };
    if pcm_l.is_null() || total_frames == 0 || start_frame >= end_frame || end_frame > total_frames
    {
        return -1;
    }
    let l_slice = slice::from_raw_parts(pcm_l, total_frames);
    let r_slice = if pcm_r.is_null() {
        l_slice
    } else {
        slice::from_raw_parts(pcm_r, total_frames)
    };
    match sampler.inner.load_zone(
        midi_key,
        l_slice,
        r_slice,
        start_frame,
        end_frame,
        one_shot != 0,
        choke_group,
        velocity_sensitivity,
        fade_in_frames,
        fade_out_frames,
    ) {
        Ok(_) => 0,
        Err(_) => -1,
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_sampler_note_on(
    s: *mut DspLabSampler,
    midi_key: i32,
    velocity: f32,
) {
    if let Some(sampler) = s.as_mut() {
        sampler.inner.note_on(midi_key, velocity);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_sampler_note_off(s: *mut DspLabSampler, midi_key: i32) {
    if let Some(sampler) = s.as_mut() {
        sampler.inner.note_off(midi_key);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_sampler_process(
    s: *mut DspLabSampler,
    out_l: *mut f32,
    out_r: *mut f32,
    num_frames: usize,
) {
    if let Some(sampler) = s.as_mut() {
        if !out_l.is_null() && !out_r.is_null() && out_l != out_r && num_frames > 0 {
            let l = slice::from_raw_parts_mut(out_l, num_frames);
            let r = slice::from_raw_parts_mut(out_r, num_frames);
            sampler.inner.process(l, r);
        }
    }
}

// ============================================================================
// Wave 5 Offline DSP & AURAL Measurement C ABI
// ============================================================================

#[no_mangle]
pub extern "C" fn dsplab_sinc_output_frames(
    in_frames: usize,
    src_sr: f64,
    target_sr: f64,
) -> usize {
    sinc_output_frames(in_frames, src_sr, target_sr)
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_sinc_resample_stereo(
    in_l: *const f32,
    in_r: *const f32,
    in_frames: usize,
    src_sr: f64,
    target_sr: f64,
    out_l: *mut f32,
    out_r: *mut f32,
    out_capacity: usize,
    out_written: *mut usize,
) -> i32 {
    if in_l.is_null()
        || in_r.is_null()
        || out_l.is_null()
        || out_r.is_null()
        || out_l == out_r
        || in_frames == 0
    {
        return -1;
    }
    let needed = sinc_output_frames(in_frames, src_sr, target_sr);
    if needed == 0 {
        return -1;
    }
    if out_capacity < needed {
        return -2;
    }

    let src_l = slice::from_raw_parts(in_l, in_frames).to_vec();
    let src_r = slice::from_raw_parts(in_r, in_frames).to_vec();
    let dst_l = slice::from_raw_parts_mut(out_l, needed);
    let dst_r = slice::from_raw_parts_mut(out_r, needed);

    match sinc_resample_stereo(&src_l, &src_r, src_sr, target_sr, dst_l, dst_r) {
        Ok(written) => {
            if !out_written.is_null() {
                *out_written = written;
            }
            0
        }
        Err(_) => -3,
    }
}

#[no_mangle]
pub extern "C" fn dsplab_pvoc_output_frames(in_frames: usize, stretch_ratio: f64) -> usize {
    pvoc_output_frames(in_frames, stretch_ratio)
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_pvoc_time_stretch_stereo(
    in_l: *const f32,
    in_r: *const f32,
    in_frames: usize,
    sample_rate: f64,
    stretch_ratio: f64,
    out_l: *mut f32,
    out_r: *mut f32,
    out_capacity: usize,
    out_written: *mut usize,
) -> i32 {
    if in_l.is_null()
        || in_r.is_null()
        || out_l.is_null()
        || out_r.is_null()
        || out_l == out_r
        || in_frames == 0
    {
        return -1;
    }
    let needed = pvoc_output_frames(in_frames, stretch_ratio);
    if needed == 0 {
        return -1;
    }
    if out_capacity < needed {
        return -2;
    }

    let src_l = slice::from_raw_parts(in_l, in_frames).to_vec();
    let src_r = slice::from_raw_parts(in_r, in_frames).to_vec();
    let dst_l = slice::from_raw_parts_mut(out_l, needed);
    let dst_r = slice::from_raw_parts_mut(out_r, needed);

    match pvoc_time_stretch_stereo(&src_l, &src_r, sample_rate, stretch_ratio, dst_l, dst_r) {
        Ok(written) => {
            if !out_written.is_null() {
                *out_written = written;
            }
            0
        }
        Err(_) => -3,
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_aural_measure_stereo(
    in_l: *const f32,
    in_r: *const f32,
    total_frames: usize,
    start_frame: usize,
    end_frame: usize,
    sample_rate: f64,
    out_metrics: *mut DspLabAuralMetrics,
) -> i32 {
    if in_l.is_null()
        || in_r.is_null()
        || out_metrics.is_null()
        || total_frames == 0
        || start_frame >= end_frame
        || end_frame > total_frames
    {
        return -1;
    }

    let src_l = slice::from_raw_parts(in_l, total_frames);
    let src_r = slice::from_raw_parts(in_r, total_frames);

    match aural_measure_stereo(src_l, src_r, start_frame, end_frame, sample_rate) {
        Ok(m) => {
            *out_metrics = DspLabAuralMetrics {
                integrated_lufs: m.integrated_lufs,
                max_momentary_lufs: m.max_momentary_lufs,
                max_short_term_lufs: m.max_short_term_lufs,
                true_peak_dbtp: m.true_peak_dbtp,
                true_peak_frame: m.true_peak_frame,
                spectral_centroid_hz: m.spectral_centroid_hz,
                mean_spectral_flux: m.mean_spectral_flux,
                analyzed_start_frame: m.analyzed_start_frame,
                analyzed_end_frame: m.analyzed_end_frame,
            };
            0
        }
        Err(_) => -2,
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_stem_eq_mid_side(
    in_l: *const f32,
    in_r: *const f32,
    num_frames: usize,
    sample_rate: f64,
    hp_hz: f32,
    lp_hz: f32,
    mid_gain: f32,
    side_gain: f32,
    out_l: *mut f32,
    out_r: *mut f32,
) -> i32 {
    if in_l.is_null()
        || in_r.is_null()
        || out_l.is_null()
        || out_r.is_null()
        || out_l == out_r
        || num_frames == 0
    {
        return -1;
    }

    let src_l = slice::from_raw_parts(in_l, num_frames).to_vec();
    let src_r = slice::from_raw_parts(in_r, num_frames).to_vec();
    let dst_l = slice::from_raw_parts_mut(out_l, num_frames);
    let dst_r = slice::from_raw_parts_mut(out_r, num_frames);

    match stem_eq_mid_side(
        &src_l,
        &src_r,
        sample_rate,
        hp_hz,
        lp_hz,
        mid_gain,
        side_gain,
        dst_l,
        dst_r,
    ) {
        Ok(()) => 0,
        Err(_) => -2,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::f64::consts::{PI, TAU};

    #[test]
    fn ffi_wave4_symbols_roundtrip() {
        unsafe {
            // 1. Synth sustain + panic + seek_flush
            let synth = dsplab_synth_create(48_000.0, 256);
            assert!(!synth.is_null());
            dsplab_synth_set_sustain(synth, 1);
            dsplab_synth_note_on(synth, 60, 0.8);
            let mut l = [0.0_f32; 256];
            let mut r = [0.0_f32; 256];
            dsplab_synth_process(synth, l.as_mut_ptr(), r.as_mut_ptr(), 256);
            dsplab_synth_note_off(synth, 60);
            dsplab_synth_process(synth, l.as_mut_ptr(), r.as_mut_ptr(), 256);
            assert!(l.iter().any(|&x| x.abs() > 1e-3));
            dsplab_synth_panic(synth);
            dsplab_synth_process(synth, l.as_mut_ptr(), r.as_mut_ptr(), 256);
            assert!(l.iter().all(|&x| x == 0.0));
            dsplab_synth_note_on(synth, 64, 0.8);
            dsplab_synth_process(synth, l.as_mut_ptr(), r.as_mut_ptr(), 256);
            dsplab_synth_seek_flush(synth);
            dsplab_synth_process(synth, l.as_mut_ptr(), r.as_mut_ptr(), 256);
            dsplab_synth_destroy(synth);

            // 2. FX processor C ABI
            let fx = dsplab_fx_create(48_000.0, 256);
            assert!(!fx.is_null());
            assert!(dsplab_fx_latency_samples(fx) > 0);
            assert!(dsplab_fx_tail_samples(fx) > dsplab_fx_latency_samples(fx));
            dsplab_fx_set_param(fx, 4, -1.0);
            dsplab_fx_set_param(fx, 5, 0.4);
            let dry = [0.5_f32; 256];
            dsplab_fx_process(
                fx,
                dry.as_ptr(),
                dry.as_ptr(),
                l.as_mut_ptr(),
                r.as_mut_ptr(),
                256,
            );
            assert!(l.iter().all(|x| x.is_finite()));
            dsplab_fx_reset(fx);
            dsplab_fx_destroy(fx);

            // 3. Sampler C ABI
            let sampler = dsplab_sampler_create(48_000.0, 256);
            assert!(!sampler.is_null());
            let pcm = [0.42_f32; 128];
            let rc = dsplab_sampler_load_zone(
                sampler,
                36,
                pcm.as_ptr(),
                pcm.as_ptr(),
                128,
                16,
                48,
                1,
                1,
                0.0,
                0,
                0,
            );
            assert_eq!(rc, 0);
            dsplab_sampler_note_on(sampler, 36, 0.5);
            dsplab_sampler_process(sampler, l.as_mut_ptr(), r.as_mut_ptr(), 64);
            assert_eq!(l[0], 0.42);
            assert_eq!(l[31], 0.42);
            assert_eq!(l[32], 0.0);
            dsplab_sampler_note_off(sampler, 36);
            dsplab_sampler_destroy(sampler);
        }
    }

    #[test]
    fn ffi_wave5_symbols_roundtrip_and_error_guards() {
        unsafe {
            // 1. Sinc Resampler C ABI
            let n_44 = 4_410usize;
            let in_l: Vec<f32> = (0..n_44)
                .map(|i| (TAU * 1000.0 * (i as f64) / 44_100.0).sin() as f32)
                .collect();
            let in_r = in_l.clone();
            let n_48 = dsplab_sinc_output_frames(n_44, 44_100.0, 48_000.0);
            assert_eq!(n_48, 4_800);
            let mut out_l = vec![0.0_f32; n_48];
            let mut out_r = vec![0.0_f32; n_48];
            let mut written = 0usize;
            assert!(
                dsplab_sinc_resample_stereo(
                    std::ptr::null(),
                    in_r.as_ptr(),
                    n_44,
                    44_100.0,
                    48_000.0,
                    out_l.as_mut_ptr(),
                    out_r.as_mut_ptr(),
                    n_48,
                    &mut written
                ) < 0
            );
            let rc_sinc = dsplab_sinc_resample_stereo(
                in_l.as_ptr(),
                in_r.as_ptr(),
                n_44,
                44_100.0,
                48_000.0,
                out_l.as_mut_ptr(),
                out_r.as_mut_ptr(),
                n_48,
                &mut written,
            );
            assert_eq!(rc_sinc, 0);
            assert_eq!(written, n_48);

            // 2. Phase Vocoder C ABI
            let n_stretch = dsplab_pvoc_output_frames(n_48, 1.25);
            assert_eq!(n_stretch, 6_000);
            let mut pv_l = vec![0.0_f32; n_stretch];
            let mut pv_r = vec![0.0_f32; n_stretch];
            let mut pv_written = 0usize;
            let rc_pvoc = dsplab_pvoc_time_stretch_stereo(
                out_l.as_ptr(),
                out_r.as_ptr(),
                n_48,
                48_000.0,
                1.25,
                pv_l.as_mut_ptr(),
                pv_r.as_mut_ptr(),
                n_stretch,
                &mut pv_written,
            );
            assert_eq!(rc_pvoc, 0);
            assert_eq!(pv_written, n_stretch);

            // 3. AURAL Measure C ABI
            let n_meas = 24_000usize;
            let tp_sig: Vec<f32> = (0..n_meas)
                .map(|i| (2.0_f64.sqrt() * (PI * 0.5 * (i as f64) + PI * 0.25).cos()) as f32)
                .collect();
            let mut metrics = DspLabAuralMetrics::default();
            assert!(
                dsplab_aural_measure_stereo(
                    tp_sig.as_ptr(),
                    tp_sig.as_ptr(),
                    n_meas,
                    500,
                    500,
                    48_000.0,
                    &mut metrics
                ) < 0
            );
            let rc_aural = dsplab_aural_measure_stereo(
                tp_sig.as_ptr(),
                tp_sig.as_ptr(),
                n_meas,
                100,
                n_meas - 100,
                48_000.0,
                &mut metrics,
            );
            assert_eq!(rc_aural, 0);
            assert!(metrics.true_peak_dbtp > 2.5);
            assert_eq!(metrics.analyzed_start_frame, 100);
            assert_eq!(metrics.analyzed_end_frame, n_meas - 100);

            // 4. Stem EQ Mid-Side C ABI
            let mut eq_l = vec![0.0_f32; n_48];
            let mut eq_r = vec![0.0_f32; n_48];
            let rc_stem = dsplab_stem_eq_mid_side(
                out_l.as_ptr(),
                out_r.as_ptr(),
                n_48,
                48_000.0,
                80.0,
                12_000.0,
                1.0,
                0.0,
                eq_l.as_mut_ptr(),
                eq_r.as_mut_ptr(),
            );
            assert_eq!(rc_stem, 0);
            assert!(eq_l.iter().all(|x| x.is_finite()));
        }
    }
}
