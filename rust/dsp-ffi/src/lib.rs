use std::slice;

use dsp_core::{DspEffectProcessor, FilterType, PolySynth, SampleZoneEngine, Waveform};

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

#[cfg(test)]
mod tests {
    use super::*;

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
}
