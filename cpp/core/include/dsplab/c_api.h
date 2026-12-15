#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dsplab_synth dsplab_synth_t;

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
  DSPLAB_PARAM_UNISON_DETUNE_CENTS = 17
} dsplab_param_id_t;

dsplab_synth_t* dsplab_synth_create(double sample_rate, size_t max_block_size);
void dsplab_synth_destroy(dsplab_synth_t* synth);
void dsplab_synth_reset(dsplab_synth_t* synth);
void dsplab_synth_note_on(dsplab_synth_t* synth, int32_t midi_note, float velocity);
void dsplab_synth_note_off(dsplab_synth_t* synth, int32_t midi_note);
void dsplab_synth_set_note_expression(dsplab_synth_t* synth, int32_t midi_note, float pitch_bend_semis, float timbre, float pressure);
void dsplab_synth_set_param(dsplab_synth_t* synth, dsplab_param_id_t param, float value);
void dsplab_synth_process(dsplab_synth_t* synth, float* out_l, float* out_r, size_t num_frames);

#ifdef __cplusplus
}
#endif
