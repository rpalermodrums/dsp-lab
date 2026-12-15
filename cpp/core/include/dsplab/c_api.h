#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dsplab_synth dsplab_synth_t;
typedef struct dsplab_fx dsplab_fx_t;
typedef struct dsplab_sampler dsplab_sampler_t;
typedef struct dsplab_transport dsplab_transport_t;

typedef enum dsplab_param_id {
  DSPLAB_PARAM_WAVEFORM = 0,
  DSPLAB_PARAM_CUTOFF_HZ = 1,
  DSPLAB_PARAM_RESONANCE_Q = 2,
  DSPLAB_PARAM_ATTACK_SEC = 3,
  DSPLAB_PARAM_DECAY_SEC = 4,
  DSPLAB_PARAM_SUSTAIN_LEVEL = 5,
  DSPLAB_PARAM_RELEASE_SEC = 6,
  DSPLAB_PARAM_DELAY_TIME_SEC = 7,
  DSPLAB_PARAM_DELAY_FEEDBACK = 8,
  DSPLAB_PARAM_DELAY_MIX = 9,
  DSPLAB_PARAM_MASTER_GAIN = 10,
  DSPLAB_PARAM_FILTER_ENV_AMT = 11,
  DSPLAB_PARAM_LFO_RATE_HZ = 12,
  DSPLAB_PARAM_LFO_DEPTH = 13,
  DSPLAB_PARAM_DRIVE = 14,
  DSPLAB_PARAM_FILTER_TYPE = 15,
  DSPLAB_PARAM_UNISON_VOICES = 16,
  DSPLAB_PARAM_UNISON_DETUNE_CENTS = 17,
  DSPLAB_PARAM_PITCH_BEND_RANGE_SEMIS = 18
} dsplab_param_id_t;

typedef enum dsplab_fx_param_id {
  DSPLAB_FX_PARAM_CHORUS_MIX = 0,
  DSPLAB_FX_PARAM_PHASER_MIX = 1,
  DSPLAB_FX_PARAM_COMP_THRESH_DB = 2,
  DSPLAB_FX_PARAM_COMP_RATIO = 3,
  DSPLAB_FX_PARAM_LIMITER_CEILING_DB = 4,
  DSPLAB_FX_PARAM_REVERB_MIX = 5,
  DSPLAB_FX_PARAM_REVERB_DECAY = 6,
  DSPLAB_FX_PARAM_REVERB_DAMPING = 7
} dsplab_fx_param_id_t;

/* PolySynth C ABI */
dsplab_synth_t* dsplab_synth_create(double sample_rate, size_t max_block_size);
void dsplab_synth_destroy(dsplab_synth_t* synth);
void dsplab_synth_reset(dsplab_synth_t* synth);
void dsplab_synth_note_on(dsplab_synth_t* synth, int32_t midi_note, float velocity);
void dsplab_synth_note_off(dsplab_synth_t* synth, int32_t midi_note);
void dsplab_synth_set_note_expression(dsplab_synth_t* synth, int32_t midi_note, float pitch_bend_semis, float timbre, float pressure);
void dsplab_synth_set_sustain(dsplab_synth_t* synth, int32_t pedal_down);
void dsplab_synth_panic(dsplab_synth_t* synth);
void dsplab_synth_seek_flush(dsplab_synth_t* synth);
void dsplab_synth_set_param(dsplab_synth_t* synth, dsplab_param_id_t param, float value);
void dsplab_synth_process(dsplab_synth_t* synth, float* out_l, float* out_r, size_t num_frames);

/* 2-in/2-out Stereo FX Processor C ABI */
dsplab_fx_t* dsplab_fx_create(double sample_rate, size_t max_block_size);
void dsplab_fx_destroy(dsplab_fx_t* fx);
void dsplab_fx_reset(dsplab_fx_t* fx);
void dsplab_fx_set_param(dsplab_fx_t* fx, uint32_t param_id, float value);
size_t dsplab_fx_latency_samples(const dsplab_fx_t* fx);
size_t dsplab_fx_tail_samples(const dsplab_fx_t* fx);
void dsplab_fx_process(dsplab_fx_t* fx, const float* in_l, const float* in_r, float* out_l, float* out_r, size_t num_frames);

/* Frame-Accurate Sample-Zone Playback Engine C ABI */
dsplab_sampler_t* dsplab_sampler_create(double sample_rate, size_t max_block_size);
void dsplab_sampler_destroy(dsplab_sampler_t* s);
int32_t dsplab_sampler_load_zone(dsplab_sampler_t* s, int32_t midi_key, const float* pcm_l, const float* pcm_r,
                                 size_t total_frames, size_t start_frame, size_t end_frame, int32_t one_shot,
                                 int32_t choke_group, float velocity_sensitivity, size_t fade_in_frames,
                                 size_t fade_out_frames);
void dsplab_sampler_note_on(dsplab_sampler_t* s, int32_t midi_key, float velocity);
void dsplab_sampler_note_off(dsplab_sampler_t* s, int32_t midi_key);
void dsplab_sampler_process(dsplab_sampler_t* s, float* out_l, float* out_r, size_t num_frames);

/* Wave 5 Offline DSP & AURAL Measurement Kernels C ABI */
typedef struct dsplab_aural_metrics {
  double integrated_lufs;
  double max_momentary_lufs;
  double max_short_term_lufs;
  double true_peak_dbtp;
  size_t true_peak_frame;
  double spectral_centroid_hz;
  double mean_spectral_flux;
  size_t analyzed_start_frame;
  size_t analyzed_end_frame;
} dsplab_aural_metrics_t;

size_t dsplab_sinc_output_frames(size_t in_frames, double src_sr, double target_sr);
int32_t dsplab_sinc_resample_stereo(
    const float* in_l, const float* in_r, size_t in_frames,
    double src_sr, double target_sr,
    float* out_l, float* out_r, size_t out_capacity,
    size_t* out_written);

size_t dsplab_pvoc_output_frames(size_t in_frames, double stretch_ratio);
int32_t dsplab_pvoc_time_stretch_stereo(
    const float* in_l, const float* in_r, size_t in_frames,
    double sample_rate, double stretch_ratio,
    float* out_l, float* out_r, size_t out_capacity,
    size_t* out_written);

int32_t dsplab_aural_measure_stereo(
    const float* in_l, const float* in_r, size_t total_frames,
    size_t start_frame, size_t end_frame, double sample_rate,
    dsplab_aural_metrics_t* out_metrics);

int32_t dsplab_stem_eq_mid_side(
    const float* in_l, const float* in_r, size_t num_frames,
    double sample_rate, float hp_hz, float lp_hz,
    float mid_gain, float side_gain,
    float* out_l, float* out_r);

/* Wave 6 Glass-Box Qualification (E3-E7) & Multi-Channel Reference Rendering C ABI */
typedef enum dsplab_event_kind {
  DSPLAB_EVT_NOTE_ON_CH = 0,
  DSPLAB_EVT_NOTE_OFF_CH = 1,
  DSPLAB_EVT_CH_EXPR = 2,
  DSPLAB_EVT_PARAM_SET = 3,
  DSPLAB_EVT_SUSTAIN = 4,
  DSPLAB_EVT_SEEK_FLUSH = 5
} dsplab_event_kind_t;

typedef enum dsplab_fx_bypass_bit {
  DSPLAB_FX_BYPASS_CHORUS = (1u << 0),
  DSPLAB_FX_BYPASS_PHASER = (1u << 1),
  DSPLAB_FX_BYPASS_COMP_LIMITER = (1u << 2),
  DSPLAB_FX_BYPASS_FDN_REVERB = (1u << 3)
} dsplab_fx_bypass_bit_t;

typedef struct dsplab_scheduled_event {
  size_t frame_offset;
  uint8_t kind;     // 0=NoteOnCh, 1=NoteOffCh, 2=ChExpr, 3=ParamSet, 4=Sustain, 5=SeekFlush
  uint8_t channel;
  int32_t int_arg;  // midi_note or param_id or sustain_down
  float f0;         // velocity or param_value or pitch_bend_norm
  float f1;         // timbre
  float f2;         // pressure
} dsplab_scheduled_event_t;

typedef struct dsplab_preset_snapshot {
  float values[20];
} dsplab_preset_snapshot_t;

float dsplab_param_norm_to_phys(uint32_t param_id, float norm);
float dsplab_param_phys_to_norm(uint32_t param_id, float phys);
float dsplab_synth_get_param(const dsplab_synth_t* synth, uint32_t param_id);

void dsplab_synth_note_on_ch(dsplab_synth_t* synth, uint8_t channel, int32_t midi_note, float velocity);
void dsplab_synth_note_off_ch(dsplab_synth_t* synth, uint8_t channel, int32_t midi_note);
void dsplab_synth_set_ch_expression(dsplab_synth_t* synth, uint8_t channel,
                                    float pitch_bend_norm, float timbre, float pressure);

int32_t dsplab_synth_render_events(
    dsplab_synth_t* synth,
    const dsplab_scheduled_event_t* events, size_t num_events,
    float* out_l, float* out_r, size_t total_frames);

int32_t dsplab_synth_export_snapshot(const dsplab_synth_t* synth, dsplab_preset_snapshot_t* out_snap);
int32_t dsplab_synth_import_snapshot(dsplab_synth_t* synth, const dsplab_preset_snapshot_t* snap);

void dsplab_fx_set_bypass_mask(dsplab_fx_t* fx, uint32_t bypass_mask);
uint32_t dsplab_fx_get_bypass_mask(const dsplab_fx_t* fx);

/* Wave 7 Dual-Clock Musical Transport & Post-v1 Gate E9 Qualification Engine C ABI */
typedef struct dsplab_pattern_note {
  int64_t start_milli_qn;
  int64_t duration_milli_qn;
  int32_t midi_note;
  float velocity;
} dsplab_pattern_note_t;

typedef struct dsplab_transport_state {
  uint64_t hardware_frames;
  int64_t arrangement_milli_qn;
  int32_t current_bar;
  uint32_t active_pattern_id;
  uint32_t pending_pattern_id;
  uint32_t overload_recoveries;
  int32_t human_takeover_active;
} dsplab_transport_state_t;

dsplab_transport_t* dsplab_transport_create(double sample_rate, size_t max_block_size);
void dsplab_transport_destroy(dsplab_transport_t* t);
void dsplab_transport_reset(dsplab_transport_t* t);
void dsplab_transport_set_tempo(dsplab_transport_t* t, double bpm, int32_t beats_per_bar);
int32_t dsplab_transport_stage_pattern(
    dsplab_transport_t* t, uint32_t pattern_id, int64_t length_milli_qn,
    const dsplab_pattern_note_t* notes, size_t num_notes, int32_t quantize_to_bar);
void dsplab_transport_human_note_on(dsplab_transport_t* t, int32_t midi_note, float velocity);
void dsplab_transport_human_note_off(dsplab_transport_t* t, int32_t midi_note);
void dsplab_transport_set_human_takeover(dsplab_transport_t* t, int32_t active);
void dsplab_transport_notify_overload(dsplab_transport_t* t, uint32_t dropped_frames);
void dsplab_transport_panic(dsplab_transport_t* t);
void dsplab_transport_get_state(const dsplab_transport_t* t, dsplab_transport_state_t* out_state);
void dsplab_transport_process(dsplab_transport_t* t, float* out_l, float* out_r, size_t num_frames);

#ifdef __cplusplus
}
#endif
