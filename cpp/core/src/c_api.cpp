#include <cmath>
#include <cstddef>
#include <new>

#include "dsplab/aural_measure.hpp"
#include "dsplab/c_api.h"
#include "dsplab/fx_processor.hpp"
#include "dsplab/musical_transport.hpp"
#include "dsplab/param_map.hpp"
#include "dsplab/phase_vocoder.hpp"
#include "dsplab/poly_synth.hpp"
#include "dsplab/sample_zone_engine.hpp"
#include "dsplab/sinc_resampler.hpp"

static_assert(sizeof(dsplab_scheduled_event_t) == sizeof(dsplab::ScheduledEvent),
              "ScheduledEvent C/C++ ABI size mismatch");
static_assert(offsetof(dsplab_scheduled_event_t, frame_offset) == offsetof(dsplab::ScheduledEvent, frameOffset));
static_assert(offsetof(dsplab_scheduled_event_t, kind) == offsetof(dsplab::ScheduledEvent, kind));
static_assert(offsetof(dsplab_scheduled_event_t, channel) == offsetof(dsplab::ScheduledEvent, channel));
static_assert(offsetof(dsplab_scheduled_event_t, int_arg) == offsetof(dsplab::ScheduledEvent, intArg));
static_assert(offsetof(dsplab_scheduled_event_t, f0) == offsetof(dsplab::ScheduledEvent, f0));
static_assert(offsetof(dsplab_scheduled_event_t, f1) == offsetof(dsplab::ScheduledEvent, f1));
static_assert(offsetof(dsplab_scheduled_event_t, f2) == offsetof(dsplab::ScheduledEvent, f2));

static_assert(sizeof(dsplab_pattern_note_t) == sizeof(dsplab::PatternNote),
              "PatternNote C/C++ ABI size mismatch");
static_assert(offsetof(dsplab_pattern_note_t, start_milli_qn) == offsetof(dsplab::PatternNote, startMilliQn));
static_assert(offsetof(dsplab_pattern_note_t, duration_milli_qn) == offsetof(dsplab::PatternNote, durationMilliQn));
static_assert(offsetof(dsplab_pattern_note_t, midi_note) == offsetof(dsplab::PatternNote, midiNote));
static_assert(offsetof(dsplab_pattern_note_t, velocity) == offsetof(dsplab::PatternNote, velocity));

static_assert(sizeof(dsplab_transport_state_t) == sizeof(dsplab::TransportState),
              "TransportState C/C++ ABI size mismatch");
static_assert(offsetof(dsplab_transport_state_t, hardware_frames) == offsetof(dsplab::TransportState, hardwareFrames));
static_assert(offsetof(dsplab_transport_state_t, arrangement_milli_qn) ==
              offsetof(dsplab::TransportState, arrangementMilliQn));
static_assert(offsetof(dsplab_transport_state_t, current_bar) == offsetof(dsplab::TransportState, currentBar));
static_assert(offsetof(dsplab_transport_state_t, active_pattern_id) ==
              offsetof(dsplab::TransportState, activePatternId));
static_assert(offsetof(dsplab_transport_state_t, pending_pattern_id) ==
              offsetof(dsplab::TransportState, pendingPatternId));
static_assert(offsetof(dsplab_transport_state_t, overload_recoveries) ==
              offsetof(dsplab::TransportState, overloadRecoveries));
static_assert(offsetof(dsplab_transport_state_t, human_takeover_active) ==
              offsetof(dsplab::TransportState, humanTakeoverActive));

struct dsplab_synth {
  dsplab::PolySynth impl;
};

struct dsplab_fx {
  dsplab::DspEffectProcessor impl;
};

struct dsplab_sampler {
  dsplab::SampleZoneEngine impl;
};

struct dsplab_transport {
  dsplab::MusicalTransport impl;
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
  synth->impl.setParamById(static_cast<uint32_t>(param), value);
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

/* ---- Wave 6 Glass-Box Qualification (E3-E7) & Multi-Channel Reference Rendering ---- */

float dsplab_param_norm_to_phys(uint32_t param_id, float norm) {
  return dsplab::paramNormToPhys(param_id, norm);
}

float dsplab_param_phys_to_norm(uint32_t param_id, float phys) {
  return dsplab::paramPhysToNorm(param_id, phys);
}

float dsplab_synth_get_param(const dsplab_synth_t* synth, uint32_t param_id) {
  return synth ? synth->impl.getParamById(param_id) : 0.0f;
}

void dsplab_synth_note_on_ch(dsplab_synth_t* synth, uint8_t channel, int32_t midi_note, float velocity) {
  if (synth) {
    synth->impl.noteOnChannel(channel, static_cast<int>(midi_note), velocity);
  }
}

void dsplab_synth_note_off_ch(dsplab_synth_t* synth, uint8_t channel, int32_t midi_note) {
  if (synth) {
    synth->impl.noteOffChannel(channel, static_cast<int>(midi_note));
  }
}

void dsplab_synth_set_ch_expression(dsplab_synth_t* synth, uint8_t channel,
                                    float pitch_bend_norm, float timbre, float pressure) {
  if (synth) {
    synth->impl.setChannelExpression(channel, pitch_bend_norm, timbre, pressure);
  }
}

int32_t dsplab_synth_render_events(dsplab_synth_t* synth,
                                   const dsplab_scheduled_event_t* events, size_t num_events,
                                   float* out_l, float* out_r, size_t total_frames) {
  if (!synth) {
    return -1;
  }
  if (total_frames > 0 && (!out_l || !out_r || out_l == out_r)) {
    return -1;
  }
  if (num_events > 0 && !events) {
    return -1;
  }
  const auto* cppEvents = reinterpret_cast<const dsplab::ScheduledEvent*>(events);
  synth->impl.renderEvents(cppEvents, num_events, out_l, out_r, total_frames);
  return 0;
}

int32_t dsplab_synth_export_snapshot(const dsplab_synth_t* synth, dsplab_preset_snapshot_t* out_snap) {
  if (!synth || !out_snap) {
    return -1;
  }
  synth->impl.exportSnapshot(out_snap->values);
  return 0;
}

int32_t dsplab_synth_import_snapshot(dsplab_synth_t* synth, const dsplab_preset_snapshot_t* snap) {
  if (!synth || !snap) {
    return -1;
  }
  for (size_t i = 0; i < dsplab::kNumSynthParams; ++i) {
    if (!std::isfinite(snap->values[i])) {
      return -2;
    }
  }
  synth->impl.importSnapshot(snap->values);
  return 0;
}

void dsplab_fx_set_bypass_mask(dsplab_fx_t* fx, uint32_t bypass_mask) {
  if (fx) {
    fx->impl.setBypassMask(bypass_mask);
  }
}

uint32_t dsplab_fx_get_bypass_mask(const dsplab_fx_t* fx) {
  return fx ? fx->impl.getBypassMask() : 0u;
}

/* ---- Wave 7 Dual-Clock Musical Transport & Post-v1 Gate E9 Qualification Engine ---- */

dsplab_transport_t* dsplab_transport_create(double sample_rate, size_t max_block_size) {
  auto* t = new (std::nothrow) dsplab_transport();
  if (t) {
    t->impl.prepare(sample_rate, max_block_size);
  }
  return t;
}

void dsplab_transport_destroy(dsplab_transport_t* t) {
  delete t;
}

void dsplab_transport_reset(dsplab_transport_t* t) {
  if (t) {
    t->impl.reset();
  }
}

void dsplab_transport_set_tempo(dsplab_transport_t* t, double bpm, int32_t beats_per_bar) {
  if (t) {
    t->impl.setTempo(bpm, beats_per_bar);
  }
}

int32_t dsplab_transport_stage_pattern(dsplab_transport_t* t,
                                       uint32_t pattern_id,
                                       int64_t length_milli_qn,
                                       const dsplab_pattern_note_t* notes,
                                       size_t num_notes,
                                       int32_t quantize_to_bar) {
  if (!t) {
    return -1;
  }
  const auto* cppNotes = reinterpret_cast<const dsplab::PatternNote*>(notes);
  return t->impl.stagePattern(pattern_id, length_milli_qn, cppNotes, num_notes, quantize_to_bar != 0);
}

void dsplab_transport_human_note_on(dsplab_transport_t* t, int32_t midi_note, float velocity) {
  if (t) {
    t->impl.humanNoteOn(midi_note, velocity);
  }
}

void dsplab_transport_human_note_off(dsplab_transport_t* t, int32_t midi_note) {
  if (t) {
    t->impl.humanNoteOff(midi_note);
  }
}

void dsplab_transport_set_human_takeover(dsplab_transport_t* t, int32_t active) {
  if (t) {
    t->impl.setHumanTakeover(active != 0);
  }
}

void dsplab_transport_notify_overload(dsplab_transport_t* t, uint32_t dropped_frames) {
  if (t) {
    t->impl.notifyOverload(dropped_frames);
  }
}

void dsplab_transport_panic(dsplab_transport_t* t) {
  if (t) {
    t->impl.panic();
  }
}

void dsplab_transport_get_state(const dsplab_transport_t* t, dsplab_transport_state_t* out_state) {
  if (!t || !out_state) {
    return;
  }
  auto* cppState = reinterpret_cast<dsplab::TransportState*>(out_state);
  t->impl.getState(*cppState);
}

void dsplab_transport_process(dsplab_transport_t* t, float* out_l, float* out_r, size_t num_frames) {
  if (!t || num_frames == 0) {
    return;
  }
  if ((out_l == nullptr) != (out_r == nullptr)) {
    return;
  }
  t->impl.process(out_l, out_r, num_frames);
}

} // extern "C"
