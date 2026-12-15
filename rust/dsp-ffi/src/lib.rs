use std::slice;

use dsp_core::{FilterType, PolySynth, Waveform};

#[repr(C)]
pub struct DspLabSynth {
    inner: PolySynth,
}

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
pub unsafe extern "C" fn dsplab_synth_note_on(synth: *mut DspLabSynth, midi_note: i32, velocity: f32) {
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
        if !out_l.is_null() && !out_r.is_null() && num_frames > 0 {
            let l = slice::from_raw_parts_mut(out_l, num_frames);
            let r = slice::from_raw_parts_mut(out_r, num_frames);
            s.inner.process(l, r);
        }
    }
}
