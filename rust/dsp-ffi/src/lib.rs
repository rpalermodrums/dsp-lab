use std::mem::{align_of, size_of};
use std::slice;

use dsp_core::{
    aural_measure_stereo, param_norm_to_phys, param_phys_to_norm, pvoc_output_frames,
    pvoc_time_stretch_stereo, sinc_output_frames, sinc_resample_stereo, stem_eq_mid_side,
    DspEffectProcessor, MusicalTransport, PatternNote, PolySynth, SampleZoneEngine, ScheduledEvent,
    TransportState,
};

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DspLabScheduledEvent {
    pub frame_offset: usize,
    pub kind: u8,
    pub channel: u8,
    pub int_arg: i32,
    pub f0: f32,
    pub f1: f32,
    pub f2: f32,
}

const _: () = assert!(
    size_of::<DspLabScheduledEvent>() == size_of::<ScheduledEvent>()
        && align_of::<DspLabScheduledEvent>() == align_of::<ScheduledEvent>()
);

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct DspLabPresetSnapshot {
    pub values: [f32; 20],
}

impl Default for DspLabPresetSnapshot {
    fn default() -> Self {
        Self {
            values: [0.0_f32; 20],
        }
    }
}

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

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct DspLabPatternNote {
    pub start_milli_qn: i64,
    pub duration_milli_qn: i64,
    pub midi_note: i32,
    pub velocity: f32,
}

const _: () = assert!(
    size_of::<DspLabPatternNote>() == size_of::<PatternNote>()
        && align_of::<DspLabPatternNote>() == align_of::<PatternNote>()
);

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct DspLabTransportState {
    pub hardware_frames: u64,
    pub arrangement_milli_qn: i64,
    pub current_bar: i32,
    pub active_pattern_id: u32,
    pub pending_pattern_id: u32,
    pub overload_recoveries: u32,
    pub human_takeover_active: i32,
}

const _: () = assert!(
    size_of::<DspLabTransportState>() == size_of::<TransportState>()
        && align_of::<DspLabTransportState>() == align_of::<TransportState>()
);

#[repr(C)]
pub struct DspLabTransport {
    inner: MusicalTransport,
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
pub extern "C" fn dsplab_param_norm_to_phys(param_id: u32, norm: f32) -> f32 {
    param_norm_to_phys(param_id, norm)
}

#[no_mangle]
pub extern "C" fn dsplab_param_phys_to_norm(param_id: u32, phys: f32) -> f32 {
    param_phys_to_norm(param_id, phys)
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_get_param(
    synth: *const DspLabSynth,
    param_id: u32,
) -> f32 {
    if let Some(s) = synth.as_ref() {
        s.inner.get_param_by_id(param_id)
    } else {
        0.0
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_set_param(synth: *mut DspLabSynth, param: u32, value: f32) {
    if let Some(s) = synth.as_mut() {
        s.inner.set_param_by_id(param, value);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_note_on_ch(
    synth: *mut DspLabSynth,
    channel: u8,
    midi_note: i32,
    velocity: f32,
) {
    if let Some(s) = synth.as_mut() {
        s.inner.note_on_ch(channel, midi_note, velocity);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_note_off_ch(
    synth: *mut DspLabSynth,
    channel: u8,
    midi_note: i32,
) {
    if let Some(s) = synth.as_mut() {
        s.inner.note_off_ch(channel, midi_note);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_set_ch_expression(
    synth: *mut DspLabSynth,
    channel: u8,
    pitch_bend_norm: f32,
    timbre: f32,
    pressure: f32,
) {
    if let Some(s) = synth.as_mut() {
        s.inner
            .set_ch_expression(channel, pitch_bend_norm, timbre, pressure);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_render_events(
    synth: *mut DspLabSynth,
    events: *const DspLabScheduledEvent,
    num_events: usize,
    out_l: *mut f32,
    out_r: *mut f32,
    total_frames: usize,
) -> i32 {
    let Some(s) = synth.as_mut() else {
        return -1;
    };
    if num_events > 0 && events.is_null() {
        return -1;
    }
    if total_frames > 0 && (out_l.is_null() || out_r.is_null() || out_l == out_r) {
        return -1;
    }

    let evt_slice: &[ScheduledEvent] = if num_events == 0 {
        &[]
    } else {
        slice::from_raw_parts(events.cast::<ScheduledEvent>(), num_events)
    };
    let (l_slice, r_slice): (&mut [f32], &mut [f32]) = if total_frames == 0 {
        (&mut [], &mut [])
    } else {
        (
            slice::from_raw_parts_mut(out_l, total_frames),
            slice::from_raw_parts_mut(out_r, total_frames),
        )
    };

    s.inner.render_events(evt_slice, l_slice, r_slice);
    0
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_export_snapshot(
    synth: *const DspLabSynth,
    out_snap: *mut DspLabPresetSnapshot,
) -> i32 {
    let (Some(s), Some(dst)) = (synth.as_ref(), out_snap.as_mut()) else {
        return -1;
    };
    dst.values = s.inner.export_snapshot();
    0
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_synth_import_snapshot(
    synth: *mut DspLabSynth,
    snap: *const DspLabPresetSnapshot,
) -> i32 {
    let (Some(s), Some(src)) = (synth.as_mut(), snap.as_ref()) else {
        return -1;
    };
    s.inner.import_snapshot(&src.values);
    0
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
pub unsafe extern "C" fn dsplab_fx_set_bypass_mask(fx: *mut DspLabFx, bypass_mask: u32) {
    if let Some(f) = fx.as_mut() {
        f.inner.set_bypass_mask(bypass_mask);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_fx_get_bypass_mask(fx: *const DspLabFx) -> u32 {
    if let Some(f) = fx.as_ref() {
        f.inner.get_bypass_mask()
    } else {
        0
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

// ============================================================================
// Wave 7 Dual-Clock Musical Transport & Gate E9 Qualification C ABI
// ============================================================================

#[no_mangle]
pub extern "C" fn dsplab_transport_create(
    sample_rate: f64,
    max_block_size: usize,
) -> *mut DspLabTransport {
    let mut inner = MusicalTransport::new();
    inner.prepare(sample_rate, max_block_size);
    Box::into_raw(Box::new(DspLabTransport { inner }))
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_transport_destroy(t: *mut DspLabTransport) {
    if !t.is_null() {
        drop(Box::from_raw(t));
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_transport_reset(t: *mut DspLabTransport) {
    if let Some(tr) = t.as_mut() {
        tr.inner.reset();
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_transport_set_tempo(
    t: *mut DspLabTransport,
    bpm: f64,
    beats_per_bar: i32,
) {
    if let Some(tr) = t.as_mut() {
        tr.inner.set_tempo(bpm, beats_per_bar);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_transport_stage_pattern(
    t: *mut DspLabTransport,
    pattern_id: u32,
    length_milli_qn: i64,
    notes: *const DspLabPatternNote,
    num_notes: usize,
    quantize_to_bar: i32,
) -> i32 {
    let Some(tr) = t.as_mut() else {
        return -1;
    };
    if num_notes > 0 && notes.is_null() {
        return -1;
    }
    let note_slice: &[PatternNote] = if num_notes == 0 {
        &[]
    } else {
        slice::from_raw_parts(notes.cast::<PatternNote>(), num_notes)
    };
    match tr
        .inner
        .stage_pattern(pattern_id, length_milli_qn, note_slice, quantize_to_bar != 0)
    {
        Ok(()) => 0,
        Err(_) => -1,
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_transport_human_note_on(
    t: *mut DspLabTransport,
    midi_note: i32,
    velocity: f32,
) {
    if let Some(tr) = t.as_mut() {
        tr.inner.human_note_on(midi_note, velocity);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_transport_human_note_off(
    t: *mut DspLabTransport,
    midi_note: i32,
) {
    if let Some(tr) = t.as_mut() {
        tr.inner.human_note_off(midi_note);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_transport_set_human_takeover(
    t: *mut DspLabTransport,
    active: i32,
) {
    if let Some(tr) = t.as_mut() {
        tr.inner.set_human_takeover(active != 0);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_transport_notify_overload(
    t: *mut DspLabTransport,
    dropped_frames: u32,
) {
    if let Some(tr) = t.as_mut() {
        tr.inner.notify_overload(dropped_frames);
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_transport_panic(t: *mut DspLabTransport) {
    if let Some(tr) = t.as_mut() {
        tr.inner.panic();
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_transport_get_state(
    t: *const DspLabTransport,
    out_state: *mut DspLabTransportState,
) {
    if let (Some(tr), Some(dst)) = (t.as_ref(), out_state.as_mut()) {
        let s = tr.inner.state();
        *dst = DspLabTransportState {
            hardware_frames: s.hardware_frames,
            arrangement_milli_qn: s.arrangement_milli_qn,
            current_bar: s.current_bar,
            active_pattern_id: s.active_pattern_id,
            pending_pattern_id: s.pending_pattern_id,
            overload_recoveries: s.overload_recoveries,
            human_takeover_active: s.human_takeover_active,
        };
    }
}

#[no_mangle]
pub unsafe extern "C" fn dsplab_transport_process(
    t: *mut DspLabTransport,
    out_l: *mut f32,
    out_r: *mut f32,
    num_frames: usize,
) {
    if let Some(tr) = t.as_mut() {
        if !out_l.is_null() && !out_r.is_null() && out_l != out_r && num_frames > 0 {
            let l = slice::from_raw_parts_mut(out_l, num_frames);
            let r = slice::from_raw_parts_mut(out_r, num_frames);
            tr.inner.process(l, r);
        }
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

    #[test]
    fn ffi_wave6_symbols_roundtrip_and_gates() {
        unsafe {
            // E3: closed-form transfer functions & exact param readback across all 19 params
            let synth = dsplab_synth_create(48_000.0, 256);
            assert!(!synth.is_null());
            assert_eq!(dsplab_synth_get_param(synth, 18), 48.0);

            for pid in 0..19u32 {
                let norm = match pid {
                    0 => 0.5,
                    15 => 1.0,
                    16 => 3.0 / 6.0,
                    _ => 0.625,
                };
                let phys = dsplab_param_norm_to_phys(pid, norm);
                let rt = dsplab_param_phys_to_norm(pid, phys);
                assert!((rt - norm).abs() < 1e-5, "pid={pid} norm={norm} phys={phys} rt={rt}");
                dsplab_synth_set_param(synth, pid, phys);
                assert!((dsplab_synth_get_param(synth, pid) - phys).abs() < 1e-5, "pid={pid}");
            }

            // E6: export & import snapshot into fresh instance -> bit-identical render
            dsplab_synth_reset(synth);
            let mut snap = DspLabPresetSnapshot::default();
            assert_eq!(dsplab_synth_export_snapshot(synth, &mut snap), 0);
            let synth2 = dsplab_synth_create(48_000.0, 256);
            assert_eq!(dsplab_synth_import_snapshot(synth2, &snap), 0);

            // E4 & E5: MPE channels 2 & 3 on same MIDI note 60 + automation + sustain + seek_flush
            let events = [
                DspLabScheduledEvent {
                    frame_offset: 0,
                    kind: 4, // Sustain ON
                    channel: 0,
                    int_arg: 1,
                    f0: 0.0,
                    f1: 0.0,
                    f2: 0.0,
                },
                DspLabScheduledEvent {
                    frame_offset: 0,
                    kind: 0, // NoteOnCh ch=2 note=60
                    channel: 2,
                    int_arg: 60,
                    f0: 0.85,
                    f1: 0.0,
                    f2: 0.0,
                },
                DspLabScheduledEvent {
                    frame_offset: 0,
                    kind: 0, // NoteOnCh ch=3 note=60
                    channel: 3,
                    int_arg: 60,
                    f0: 0.85,
                    f1: 0.0,
                    f2: 0.0,
                },
                DspLabScheduledEvent {
                    frame_offset: 0,
                    kind: 2, // ChExpr ch=2 +0.25 bend
                    channel: 2,
                    int_arg: 0,
                    f0: 0.25,
                    f1: 0.2,
                    f2: 0.4,
                },
                DspLabScheduledEvent {
                    frame_offset: 0,
                    kind: 2, // ChExpr ch=3 -0.25 bend
                    channel: 3,
                    int_arg: 0,
                    f0: -0.25,
                    f1: -0.2,
                    f2: 0.1,
                },
                DspLabScheduledEvent {
                    frame_offset: 200,
                    kind: 3, // ParamSet cutoff
                    channel: 0,
                    int_arg: 1,
                    f0: 3200.0,
                    f1: 0.0,
                    f2: 0.0,
                },
                DspLabScheduledEvent {
                    frame_offset: 400,
                    kind: 1, // NoteOffCh ch=2 note=60 (held by sustain)
                    channel: 2,
                    int_arg: 60,
                    f0: 0.0,
                    f1: 0.0,
                    f2: 0.0,
                },
                DspLabScheduledEvent {
                    frame_offset: 700,
                    kind: 5, // SeekFlush
                    channel: 0,
                    int_arg: 0,
                    f0: 0.0,
                    f1: 0.0,
                    f2: 0.0,
                },
            ];

            let n = 1024usize;
            let mut l1 = vec![0.0_f32; n];
            let mut r1 = vec![0.0_f32; n];
            let mut l2 = vec![0.0_f32; n];
            let mut r2 = vec![0.0_f32; n];

            assert_eq!(
                dsplab_synth_render_events(
                    synth,
                    events.as_ptr(),
                    events.len(),
                    l1.as_mut_ptr(),
                    r1.as_mut_ptr(),
                    n
                ),
                0
            );
            assert_eq!(
                dsplab_synth_render_events(
                    synth2,
                    events.as_ptr(),
                    events.len(),
                    l2.as_mut_ptr(),
                    r2.as_mut_ptr(),
                    n
                ),
                0
            );

            for i in 0..n {
                assert!(l1[i].is_finite() && r1[i].is_finite());
                assert_eq!(l1[i].to_bits(), l2[i].to_bits());
                assert_eq!(r1[i].to_bits(), r2[i].to_bits());
            }
            assert_eq!(l1[900], 0.0);

            // Also test direct channel MPE FFI entry points
            dsplab_synth_note_on_ch(synth, 4, 67, 0.8);
            dsplab_synth_set_ch_expression(synth, 4, 0.1, 0.0, 0.5);
            dsplab_synth_note_off_ch(synth, 4, 67);

            dsplab_synth_destroy(synth);
            dsplab_synth_destroy(synth2);

            // E7: FX dynamic bypass mask & PDC latency toggle
            let fx = dsplab_fx_create(48_000.0, 256);
            assert_eq!(dsplab_fx_get_bypass_mask(fx), 0);
            assert_eq!(dsplab_fx_latency_samples(fx), 72);
            dsplab_fx_set_bypass_mask(fx, 1 << 2);
            assert_eq!(dsplab_fx_get_bypass_mask(fx), 1 << 2);
            assert_eq!(dsplab_fx_latency_samples(fx), 0);
            dsplab_fx_destroy(fx);
        }
    }

    #[test]
    fn ffi_wave7_transport_and_gate_e9_roundtrip() {
        unsafe {
            let tr = dsplab_transport_create(48_000.0, 257);
            assert!(!tr.is_null());
            dsplab_transport_set_tempo(tr, 120.0, 4);

            // Guard checks
            assert_eq!(
                dsplab_transport_stage_pattern(tr, 1, 0, std::ptr::null(), 0, 0),
                -1
            );
            assert_eq!(
                dsplab_transport_stage_pattern(tr, 1, 4000, std::ptr::null(), 1, 0),
                -1
            );

            let pat1 = [DspLabPatternNote {
                start_milli_qn: 0,
                duration_milli_qn: 2000,
                midi_note: 60,
                velocity: 0.85,
            }];
            let pat2 = [DspLabPatternNote {
                start_milli_qn: 0,
                duration_milli_qn: 2000,
                midi_note: 67,
                velocity: 0.9,
            }];

            assert_eq!(
                dsplab_transport_stage_pattern(tr, 1, 4000, pat1.as_ptr(), pat1.len(), 1),
                0
            );

            let mut st = DspLabTransportState::default();
            dsplab_transport_get_state(tr, &mut st);
            assert_eq!(st.active_pattern_id, 1);
            assert_eq!(st.pending_pattern_id, 0);

            let mut l = [0.0_f32; 257];
            let mut r = [0.0_f32; 257];
            dsplab_transport_process(tr, l.as_mut_ptr(), r.as_mut_ptr(), 257);

            // Stage quantized pattern 2 for bar 1 (frame 96,000)
            assert_eq!(
                dsplab_transport_stage_pattern(tr, 2, 4000, pat2.as_ptr(), pat2.len(), 1),
                0
            );
            dsplab_transport_get_state(tr, &mut st);
            assert_eq!(st.active_pattern_id, 1);
            assert_eq!(st.pending_pattern_id, 2);

            let mut total = 257usize;
            while total < 96_118 {
                dsplab_transport_process(tr, l.as_mut_ptr(), r.as_mut_ptr(), 257);
                total += 257;
            }
            dsplab_transport_get_state(tr, &mut st);
            assert_eq!(st.hardware_frames, 96_118);
            assert_eq!(st.current_bar, 1);
            assert_eq!(st.active_pattern_id, 2);
            assert_eq!(st.pending_pattern_id, 0);

            // Human takeover + live ch-0 note + E9 overload recovery + panic + reset
            dsplab_transport_set_human_takeover(tr, 1);
            dsplab_transport_human_note_on(tr, 64, 0.85);
            dsplab_transport_process(tr, l.as_mut_ptr(), r.as_mut_ptr(), 257);
            assert!(l.iter().any(|&x| x.abs() > 1e-3));

            dsplab_transport_notify_overload(tr, 1024);
            dsplab_transport_get_state(tr, &mut st);
            assert_eq!(st.overload_recoveries, 1);
            assert_eq!(st.human_takeover_active, 1);
            dsplab_transport_process(tr, l.as_mut_ptr(), r.as_mut_ptr(), 257);
            assert!(l.iter().all(|x| x.is_finite()));

            dsplab_transport_human_note_off(tr, 64);
            dsplab_transport_panic(tr);
            dsplab_transport_process(tr, l.as_mut_ptr(), r.as_mut_ptr(), 257);
            assert!(l.iter().all(|&x| x == 0.0));

            dsplab_transport_reset(tr);
            dsplab_transport_get_state(tr, &mut st);
            assert_eq!(st.hardware_frames, 0);
            assert_eq!(st.arrangement_milli_qn, 0);
            assert_eq!(st.active_pattern_id, 0);
            assert_eq!(st.overload_recoveries, 0);
            assert_eq!(st.human_takeover_active, 0);

            dsplab_transport_destroy(tr);
        }
    }
}
