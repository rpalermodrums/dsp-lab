#include <cmath>
#include <new>

#include "dsplab/aural_measure.hpp"
#include "dsplab/c_api.h"
#include "dsplab/fx_processor.hpp"
#include "dsplab/phase_vocoder.hpp"
#include "dsplab/poly_synth.hpp"
#include "dsplab/sample_zone_engine.hpp"
#include "dsplab/sinc_resampler.hpp"

struct dsplab_synth {
  dsplab::PolySynth impl;
};

struct dsplab_fx {
  dsplab::DspEffectProcessor impl;
};

struct dsplab_sampler {
  dsplab::SampleZoneEngine impl;
};

extern "C" {

/* ---- PolySynth ---- */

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

void dsplab_synth_set_sustain(dsplab_synth_t* synth, int32_t pedal_down) {
  if (synth) synth->impl.setSustainPedal(pedal_down != 0);
}

void dsplab_synth_panic(dsplab_synth_t* synth) {
  if (synth) synth->impl.panic();
}

void dsplab_synth_seek_flush(dsplab_synth_t* synth) {
  if (synth) synth->impl.seekFlush();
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

/* ---- 2-in/2-out Stereo FX Processor ---- */

dsplab_fx_t* dsplab_fx_create(double sample_rate, size_t max_block_size) {
  auto* fx = new dsplab_fx();
  fx->impl.prepare(sample_rate, max_block_size);
  return fx;
}

void dsplab_fx_destroy(dsplab_fx_t* fx) {
  delete fx;
}

void dsplab_fx_reset(dsplab_fx_t* fx) {
  if (fx) fx->impl.reset();
}

void dsplab_fx_set_param(dsplab_fx_t* fx, uint32_t param_id, float value) {
  if (fx) fx->impl.setParam(param_id, value);
}

size_t dsplab_fx_latency_samples(const dsplab_fx_t* fx) {
  return fx ? fx->impl.latencySamples() : 0;
}

size_t dsplab_fx_tail_samples(const dsplab_fx_t* fx) {
  return fx ? fx->impl.tailSamples() : 0;
}

void dsplab_fx_process(dsplab_fx_t* fx, const float* in_l, const float* in_r,
                       float* out_l, float* out_r, size_t num_frames) {
  if (fx && in_l && in_r && out_l && out_r) {
    fx->impl.process(in_l, in_r, out_l, out_r, num_frames);
  }
}

/* ---- Frame-Accurate Sample-Zone Playback Engine ---- */

dsplab_sampler_t* dsplab_sampler_create(double sample_rate, size_t max_block_size) {
  auto* s = new dsplab_sampler();
  s->impl.prepare(sample_rate, max_block_size);
  return s;
}

void dsplab_sampler_destroy(dsplab_sampler_t* s) {
  delete s;
}

int32_t dsplab_sampler_load_zone(dsplab_sampler_t* s, int32_t midi_key, const float* pcm_l,
                                 const float* pcm_r, size_t total_frames, size_t start_frame,
                                 size_t end_frame, int32_t one_shot, int32_t choke_group,
                                 float velocity_sensitivity, size_t fade_in_frames,
                                 size_t fade_out_frames) {
  if (!s) return -1;
  return s->impl.loadZone(midi_key, pcm_l, pcm_r, total_frames, start_frame, end_frame,
                          one_shot != 0, choke_group, velocity_sensitivity, fade_in_frames,
                          fade_out_frames);
}

void dsplab_sampler_note_on(dsplab_sampler_t* s, int32_t midi_key, float velocity) {
  if (s) s->impl.noteOn(midi_key, velocity);
}

void dsplab_sampler_note_off(dsplab_sampler_t* s, int32_t midi_key) {
  if (s) s->impl.noteOff(midi_key);
}

void dsplab_sampler_process(dsplab_sampler_t* s, float* out_l, float* out_r, size_t num_frames) {
  if (s && out_l && out_r) {
    s->impl.process(out_l, out_r, num_frames);
  }
}

/* ---- Wave 5 Offline DSP & AURAL Measurement Kernels ---- */

size_t dsplab_sinc_output_frames(size_t in_frames, double src_sr, double target_sr) {
  return dsplab::KaiserSincResampler::outputFrames(in_frames, src_sr, target_sr);
}

int32_t dsplab_sinc_resample_stereo(const float* in_l, const float* in_r, size_t in_frames,
                                    double src_sr, double target_sr,
                                    float* out_l, float* out_r, size_t out_capacity,
                                    size_t* out_written) {
  try {
    dsplab::KaiserSincResampler resampler;
    return resampler.resampleStereo(in_l, in_r, in_frames, src_sr, target_sr,
                                    out_l, out_r, out_capacity, out_written);
  } catch (...) {
    return -99;
  }
}

size_t dsplab_pvoc_output_frames(size_t in_frames, double stretch_ratio) {
  return dsplab::TransientPhaseVocoder::outputFrames(in_frames, stretch_ratio);
}

int32_t dsplab_pvoc_time_stretch_stereo(const float* in_l, const float* in_r, size_t in_frames,
                                        double sample_rate, double stretch_ratio,
                                        float* out_l, float* out_r, size_t out_capacity,
                                        size_t* out_written) {
  try {
    dsplab::TransientPhaseVocoder pvoc;
    return pvoc.timeStretchStereo(in_l, in_r, in_frames, sample_rate, stretch_ratio,
                                  out_l, out_r, out_capacity, out_written);
  } catch (...) {
    return -99;
  }
}

int32_t dsplab_aural_measure_stereo(const float* in_l, const float* in_r, size_t total_frames,
                                    size_t start_frame, size_t end_frame, double sample_rate,
                                    dsplab_aural_metrics_t* out_metrics) {
  if (!out_metrics) {
    return -1;
  }
  try {
    dsplab::AuralMetrics m{};
    const int32_t rc = dsplab::measureAuralStereo(in_l, in_r, total_frames,
                                                  start_frame, end_frame, sample_rate, m);
    if (rc != 0) {
      return rc;
    }
    out_metrics->integrated_lufs = m.integratedLufs;
    out_metrics->max_momentary_lufs = m.maxMomentaryLufs;
    out_metrics->max_short_term_lufs = m.maxShortTermLufs;
    out_metrics->true_peak_dbtp = m.truePeakDbtp;
    out_metrics->true_peak_frame = m.truePeakFrame;
    out_metrics->spectral_centroid_hz = m.spectralCentroidHz;
    out_metrics->mean_spectral_flux = m.meanSpectralFlux;
    out_metrics->analyzed_start_frame = m.analyzedStartFrame;
    out_metrics->analyzed_end_frame = m.analyzedEndFrame;
    return 0;
  } catch (...) {
    return -99;
  }
}

int32_t dsplab_stem_eq_mid_side(const float* in_l, const float* in_r, size_t num_frames,
                                double sample_rate, float hp_hz, float lp_hz,
                                float mid_gain, float side_gain,
                                float* out_l, float* out_r) {
  try {
    return dsplab::stemEqMidSide(in_l, in_r, num_frames, sample_rate,
                                 hp_hz, lp_hz, mid_gain, side_gain, out_l, out_r);
  } catch (...) {
    return -99;
  }
}

} // extern "C"
