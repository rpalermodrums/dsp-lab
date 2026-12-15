#include <cmath>

#include "dsplab/c_api.h"
#include "dsplab/poly_synth.hpp"

struct dsplab_synth {
  dsplab::PolySynth impl;
};

extern "C" {

dsplab_synth_t* dsplab_synth_create(double sample_rate, size_t max_block_size) {
  auto* s = new dsplab_synth();
  s->impl.prepare(sample_rate, max_block_size);
  return s;
}

void dsplab_synth_destroy(dsplab_synth_t* synth) {
  delete synth;
}

void dsplab_synth_reset(dsplab_synth_t* synth) {
  if (synth) synth->impl.reset();
}

void dsplab_synth_note_on(dsplab_synth_t* synth, int32_t midi_note, float velocity) {
  if (synth) synth->impl.noteOn(static_cast<int>(midi_note), velocity);
}

void dsplab_synth_note_off(dsplab_synth_t* synth, int32_t midi_note) {
  if (synth) synth->impl.noteOff(static_cast<int>(midi_note));
}

void dsplab_synth_set_note_expression(dsplab_synth_t* synth, int32_t midi_note,
                                      float pitch_bend_semis, float timbre, float pressure) {
  if (synth) {
    synth->impl.setNoteExpression(static_cast<int>(midi_note), pitch_bend_semis, timbre, pressure);
  }
}

void dsplab_synth_set_param(dsplab_synth_t* synth, dsplab_param_id_t param, float value) {
  if (!synth) return;
  dsplab::SynthParams p = synth->impl.params();
  switch (param) {
    case DSPLAB_PARAM_WAVEFORM:
      p.waveform = static_cast<dsplab::Waveform>(static_cast<uint8_t>(value) % 3);
      break;
    case DSPLAB_PARAM_CUTOFF_HZ:      p.cutoffHz = value; break;
    case DSPLAB_PARAM_RESONANCE_Q:    p.resonanceQ = value; break;
    case DSPLAB_PARAM_ATTACK_SEC:     p.attackSec = value; break;
    case DSPLAB_PARAM_DECAY_SEC:      p.decaySec = value; break;
    case DSPLAB_PARAM_SUSTAIN_LEVEL:  p.sustainLevel = value; break;
    case DSPLAB_PARAM_RELEASE_SEC:    p.releaseSec = value; break;
    case DSPLAB_PARAM_DELAY_TIME_SEC: p.delayTimeSec = value; break;
    case DSPLAB_PARAM_DELAY_FEEDBACK: p.delayFeedback = value; break;
    case DSPLAB_PARAM_DELAY_MIX:      p.delayMix = value; break;
    case DSPLAB_PARAM_MASTER_GAIN:    p.masterGain = value; break;
    case DSPLAB_PARAM_FILTER_ENV_AMT: p.filterEnvAmount = value; break;
    case DSPLAB_PARAM_LFO_RATE_HZ:    p.lfoRateHz = value; break;
    case DSPLAB_PARAM_LFO_DEPTH:      p.lfoDepth = value; break;
    case DSPLAB_PARAM_DRIVE:          p.drive = value; break;
    case DSPLAB_PARAM_FILTER_TYPE:
      p.filterType = (value >= 0.5f) ? dsplab::FilterType::Ladder24dB : dsplab::FilterType::SvfLowpass;
      break;
    case DSPLAB_PARAM_UNISON_VOICES:
      p.unisonVoices = static_cast<int>(std::lround(value));
      break;
    case DSPLAB_PARAM_UNISON_DETUNE_CENTS:
      p.unisonDetuneCents = value;
      break;
  }
  synth->impl.setParams(p);
}

void dsplab_synth_process(dsplab_synth_t* synth, float* out_l, float* out_r, size_t num_frames) {
  if (synth && out_l && out_r) {
    synth->impl.process(out_l, out_r, num_frames);
  }
}

} // extern "C"
