pub const MAX_SAMPLE_ZONES: usize = 16;
pub const MAX_SAMPLER_VOICES: usize = 16;
const CHOKE_KILL_SECONDS: f64 = 0.003;

#[inline]
fn hermite4(xm1: f32, x0: f32, x1: f32, x2: f32, t: f32) -> f32 {
    let c0 = x0;
    let c1 = 0.5 * (x1 - xm1);
    let c2 = xm1 - 2.5 * x0 + 2.0 * x1 - 0.5 * x2;
    let c3 = 0.5 * (x2 - xm1) + 1.5 * (x0 - x1);
    ((c3 * t + c2) * t + c1) * t + c0
}

#[derive(Clone, Debug, Default)]
struct SampleZone {
    loaded: bool,
    midi_key: i32,
    pcm_l: Vec<f32>,
    pcm_r: Vec<f32>,
    frames: usize,
    one_shot: bool,
    choke_group: i32,
    velocity_sensitivity: f32,
    fade_in_frames: usize,
    fade_out_frames: usize,
    pitch_ratio: f64,
}

#[derive(Clone, Copy, Debug, Default)]
struct SamplerVoice {
    playing: bool,
    zone_idx: usize,
    midi_key: i32,
    choke_group: i32,
    one_shot: bool,
    pos: f64,
    pitch_ratio: f64,
    gain: f32,
    age: u64,
    // Fast ~3 ms choke / gate release envelope on the playing voice
    choking: bool,
    choke_left: u32,
    choke_total: u32,
    // Last rendered stereo output + pre-allocated 3 ms voice-steal kill ramp
    last_out_l: f32,
    last_out_r: f32,
    kill_cur_l: f32,
    kill_cur_r: f32,
    kill_step_l: f32,
    kill_step_r: f32,
    kill_samples_left: u32,
}

/// Frame-accurate 16-zone / 16-voice sample-zone playback engine supporting:
/// - Exact `[start_frame, end_frame)` half-open window slicing with zero boundary leakage
/// - 4-point Hermite fractional playback (`t == 0` is bit-identical to source sample)
/// - Choke groups (`0 = none`) with ~3 ms anti-click fast-kill fade-out
/// - `one_shot` vs gated (`note_off`) playback
/// - `velocity_sensitivity` (`0.0` = fixed unity receiver gain matching Pocket's `playable_export` contract)
/// - Declared `fade_in_frames` / `fade_out_frames` (defaulting to `0` = no implicit fades)
pub struct SampleZoneEngine {
    sample_rate: f64,
    zones: [SampleZone; MAX_SAMPLE_ZONES],
    voices: [SamplerVoice; MAX_SAMPLER_VOICES],
    voice_counter: u64,
}

impl Default for SampleZoneEngine {
    fn default() -> Self {
        Self::new()
    }
}

impl SampleZoneEngine {
    pub fn new() -> Self {
        Self {
            sample_rate: 48_000.0,
            zones: std::array::from_fn(|_| SampleZone::default()),
            voices: [SamplerVoice::default(); MAX_SAMPLER_VOICES],
            voice_counter: 0,
        }
    }

    #[inline]
    fn fast_kill_frames(&self) -> u32 {
        ((self.sample_rate * CHOKE_KILL_SECONDS).round() as u32).max(1)
    }

    pub fn prepare(&mut self, sample_rate: f64, _max_block_size: usize) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        self.reset();
    }

    pub fn reset(&mut self) {
        self.voices = [SamplerVoice::default(); MAX_SAMPLER_VOICES];
        self.voice_counter = 0;
    }

    /// Registers or replaces a zone for `midi_key` from the half-open slice `[start_frame, end_frame)`.
    /// Copies only the exact `[start_frame, end_frame)` window during setup; `note_on`, `note_off`,
    /// and `process` perform zero heap allocations.
    #[allow(clippy::too_many_arguments)]
    pub fn load_zone(
        &mut self,
        midi_key: i32,
        pcm_l: &[f32],
        pcm_r: &[f32],
        start_frame: usize,
        end_frame: usize,
        one_shot: bool,
        choke_group: i32,
        velocity_sensitivity: f32,
        fade_in_frames: usize,
        fade_out_frames: usize,
    ) -> Result<usize, &'static str> {
        let total_frames = pcm_l.len().min(pcm_r.len());
        if start_frame >= end_frame || end_frame > total_frames {
            return Err("invalid [start_frame, end_frame) bounds");
        }

        let slot_idx = self
            .zones
            .iter()
            .position(|z| z.loaded && z.midi_key == midi_key)
            .or_else(|| self.zones.iter().position(|z| !z.loaded))
            .ok_or("all 16 sample zones are full")?;

        // Silence any voice currently referencing this slot before updating its PCM slice
        for v in &mut self.voices {
            if v.playing && v.zone_idx == slot_idx {
                *v = SamplerVoice::default();
            }
        }

        let len = end_frame - start_frame;
        let zone = &mut self.zones[slot_idx];
        zone.loaded = true;
        zone.midi_key = midi_key;
        zone.pcm_l.clear();
        zone.pcm_l.extend_from_slice(&pcm_l[start_frame..end_frame]);
        zone.pcm_r.clear();
        zone.pcm_r.extend_from_slice(&pcm_r[start_frame..end_frame]);
        zone.frames = len;
        zone.one_shot = one_shot;
        zone.choke_group = choke_group;
        zone.velocity_sensitivity = velocity_sensitivity.clamp(0.0, 1.0);
        zone.fade_in_frames = fade_in_frames.min(len);
        zone.fade_out_frames = fade_out_frames.min(len);
        zone.pitch_ratio = 1.0;
        Ok(slot_idx)
    }

    pub fn set_zone_pitch_ratio(&mut self, midi_key: i32, pitch_ratio: f32) {
        let ratio = pitch_ratio.clamp(0.125, 8.0) as f64;
        for z in &mut self.zones {
            if z.loaded && z.midi_key == midi_key {
                z.pitch_ratio = ratio;
            }
        }
    }

    pub fn note_on(&mut self, midi_key: i32, velocity: f32) {
        if velocity <= 0.0 {
            self.note_off(midi_key);
            return;
        }

        let Some(zone_idx) = self
            .zones
            .iter()
            .position(|z| z.loaded && z.midi_key == midi_key)
        else {
            return;
        };

        let ramp_frames = self.fast_kill_frames();
        let choke_group = self.zones[zone_idx].choke_group;
        let one_shot = self.zones[zone_idx].one_shot;
        let sens = self.zones[zone_idx].velocity_sensitivity;
        let pitch_ratio = self.zones[zone_idx].pitch_ratio;
        let vel = velocity.clamp(0.0, 1.0);
        // velocity_sensitivity == 0.0 -> exact unity gain (1.0) regardless of velocity
        let gain = (1.0 - sens) + sens * vel;

        // Choke any active voices in the same non-zero choke group with a ~3 ms fast-kill fade
        if choke_group != 0 {
            for v in &mut self.voices {
                if v.playing && v.choke_group == choke_group && !v.choking {
                    v.choking = true;
                    v.choke_left = ramp_frames;
                    v.choke_total = ramp_frames;
                }
            }
        }

        // Voice slot selection:
        // 1) Completely idle slot (!v.playing && v.kill_samples_left == 0)
        // 2) Non-playing slot finishing a kill ramp
        // 3) Already choking voice (oldest first)
        // 4) Oldest playing voice
        let slot_idx = self
            .voices
            .iter()
            .position(|v| !v.playing && v.kill_samples_left == 0)
            .or_else(|| self.voices.iter().position(|v| !v.playing))
            .or_else(|| {
                self.voices
                    .iter()
                    .enumerate()
                    .filter(|(_, v)| v.choking)
                    .min_by_key(|(_, v)| v.age)
                    .map(|(i, _)| i)
            })
            .unwrap_or_else(|| {
                self.voices
                    .iter()
                    .enumerate()
                    .min_by_key(|(_, v)| v.age)
                    .map(|(i, _)| i)
                    .unwrap_or(0)
            });

        self.voice_counter += 1;
        let v = &mut self.voices[slot_idx];

        if v.playing || v.kill_samples_left > 0 {
            let prev_l = (if v.playing { v.last_out_l } else { 0.0 })
                + (if v.kill_samples_left > 0 { v.kill_cur_l } else { 0.0 });
            let prev_r = (if v.playing { v.last_out_r } else { 0.0 })
                + (if v.kill_samples_left > 0 { v.kill_cur_r } else { 0.0 });
            if prev_l != 0.0 || prev_r != 0.0 {
                v.kill_cur_l = prev_l;
                v.kill_cur_r = prev_r;
                v.kill_step_l = prev_l / (ramp_frames as f32);
                v.kill_step_r = prev_r / (ramp_frames as f32);
                v.kill_samples_left = ramp_frames;
            } else {
                v.kill_samples_left = 0;
                v.kill_cur_l = 0.0;
                v.kill_cur_r = 0.0;
            }
        }

        v.playing = true;
        v.zone_idx = zone_idx;
        v.midi_key = midi_key;
        v.choke_group = choke_group;
        v.one_shot = one_shot;
        v.pos = 0.0;
        v.pitch_ratio = pitch_ratio;
        v.gain = gain;
        v.age = self.voice_counter;
        v.choking = false;
        v.choke_left = 0;
        v.choke_total = 0;
        v.last_out_l = 0.0;
        v.last_out_r = 0.0;
    }

    pub fn note_off(&mut self, midi_key: i32) {
        let ramp_frames = self.fast_kill_frames();
        for v in &mut self.voices {
            if v.playing && !v.one_shot && v.midi_key == midi_key && !v.choking {
                v.choking = true;
                v.choke_left = ramp_frames;
                v.choke_total = ramp_frames;
            }
        }
    }

    pub fn process(&mut self, out_l: &mut [f32], out_r: &mut [f32]) {
        let frames = out_l.len().min(out_r.len());
        out_l[..frames].fill(0.0);
        out_r[..frames].fill(0.0);

        for i in 0..frames {
            let mut sum_l = 0.0_f32;
            let mut sum_r = 0.0_f32;

            for v in &mut self.voices {
                if v.kill_samples_left > 0 {
                    sum_l += v.kill_cur_l;
                    sum_r += v.kill_cur_r;
                    v.kill_cur_l -= v.kill_step_l;
                    v.kill_cur_r -= v.kill_step_r;
                    v.kill_samples_left -= 1;
                    if v.kill_samples_left == 0 {
                        v.kill_cur_l = 0.0;
                        v.kill_cur_r = 0.0;
                    }
                }

                if !v.playing {
                    continue;
                }

                let zone = &self.zones[v.zone_idx];
                let zlen = zone.frames;
                if !zone.loaded || zlen == 0 || v.pos >= zlen as f64 {
                    v.playing = false;
                    v.choking = false;
                    v.last_out_l = 0.0;
                    v.last_out_r = 0.0;
                    continue;
                }

                let idx0 = v.pos.floor() as usize;
                let frac = (v.pos - idx0 as f64) as f32;
                let last_idx = zlen - 1;

                let (raw_l, raw_r) = if frac == 0.0 {
                    (zone.pcm_l[idx0], zone.pcm_r[idx0])
                } else {
                    let im1 = idx0.saturating_sub(1);
                    let i1 = (idx0 + 1).min(last_idx);
                    let i2 = (idx0 + 2).min(last_idx);
                    let l = hermite4(
                        zone.pcm_l[im1],
                        zone.pcm_l[idx0],
                        zone.pcm_l[i1],
                        zone.pcm_l[i2],
                        frac,
                    );
                    let r = hermite4(
                        zone.pcm_r[im1],
                        zone.pcm_r[idx0],
                        zone.pcm_r[i1],
                        zone.pcm_r[i2],
                        frac,
                    );
                    (l, r)
                };

                let mut env = v.gain;
                if zone.fade_in_frames > 0 && v.pos < zone.fade_in_frames as f64 {
                    env *= (v.pos / zone.fade_in_frames as f64).clamp(0.0, 1.0) as f32;
                }
                if zone.fade_out_frames > 0 {
                    let rem = (zlen as f64 - v.pos).max(0.0);
                    if rem < zone.fade_out_frames as f64 {
                        env *= (rem / zone.fade_out_frames as f64).clamp(0.0, 1.0) as f32;
                    }
                }
                if v.choking {
                    if v.choke_left == 0 {
                        v.playing = false;
                        v.choking = false;
                        v.last_out_l = 0.0;
                        v.last_out_r = 0.0;
                        continue;
                    }
                    let choke_env = v.choke_left as f32 / (v.choke_total.max(1) as f32);
                    env *= choke_env;
                    v.choke_left -= 1;
                    if v.choke_left == 0 {
                        let sl = raw_l * env;
                        let sr = raw_r * env;
                        sum_l += sl;
                        sum_r += sr;
                        v.playing = false;
                        v.choking = false;
                        v.last_out_l = 0.0;
                        v.last_out_r = 0.0;
                        continue;
                    }
                }

                let sl = raw_l * env;
                let sr = raw_r * env;
                v.last_out_l = sl;
                v.last_out_r = sr;
                sum_l += sl;
                sum_r += sr;

                v.pos += v.pitch_ratio;
                if v.pos >= zlen as f64 {
                    v.playing = false;
                    v.choking = false;
                    v.last_out_l = 0.0;
                    v.last_out_r = 0.0;
                }
            }

            out_l[i] = sum_l;
            out_r[i] = sum_r;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn exact_half_open_window_slicing_and_zero_velocity_sensitivity_invariance() {
        let mut engine = SampleZoneEngine::new();
        engine.prepare(48_000.0, 256);

        // Build source buffer with sentinel values outside [20, 50)
        let mut src_l = vec![99.0_f32; 100];
        let mut src_r = vec![-99.0_f32; 100];
        for i in 20..50 {
            src_l[i] = ((i - 20) as f32 + 1.0) * 0.02;
            src_r[i] = -src_l[i] * 0.5;
        }

        engine
            .load_zone(36, &src_l, &src_r, 20, 50, true, 0, 0.0, 0, 0)
            .unwrap();

        // Trigger at velocity 0.25 vs 1.0 -> velocity_sensitivity == 0.0 MUST produce bit-identical unity gain
        engine.note_on(36, 0.25);
        let mut out_l_low = vec![0.0_f32; 64];
        let mut out_r_low = vec![0.0_f32; 64];
        engine.process(&mut out_l_low, &mut out_r_low);

        engine.note_on(36, 1.0);
        let mut out_l_high = vec![0.0_f32; 64];
        let mut out_r_high = vec![0.0_f32; 64];
        engine.process(&mut out_l_high, &mut out_r_high);

        // Exact 30 frames [20, 50), zero sentinel leakage, exact 0.0 from frame 30 onward
        for k in 0..30 {
            assert_eq!(out_l_low[k].to_bits(), src_l[20 + k].to_bits());
            assert_eq!(out_r_low[k].to_bits(), src_r[20 + k].to_bits());
            assert_eq!(out_l_low[k].to_bits(), out_l_high[k].to_bits());
            assert_eq!(out_r_low[k].to_bits(), out_r_high[k].to_bits());
        }
        for k in 30..64 {
            assert_eq!(out_l_low[k], 0.0);
            assert_eq!(out_r_low[k], 0.0);
            assert_eq!(out_l_high[k], 0.0);
            assert_eq!(out_r_high[k], 0.0);
        }
    }

    #[test]
    fn choke_group_silences_open_hat_smoothly_within_3ms() {
        let mut engine = SampleZoneEngine::new();
        engine.prepare(48_000.0, 256);

        let long_open = vec![0.6_f32; 4000];
        let short_closed = vec![0.3_f32; 60];

        // Both pads in choke_group = 1
        engine
            .load_zone(46, &long_open, &long_open, 0, 4000, true, 1, 0.0, 0, 0)
            .unwrap();
        engine
            .load_zone(42, &short_closed, &short_closed, 0, 60, true, 1, 0.0, 0, 0)
            .unwrap();

        engine.note_on(46, 0.9);
        let mut pre_l = vec![0.0_f32; 100];
        let mut pre_r = vec![0.0_f32; 100];
        engine.process(&mut pre_l, &mut pre_r);
        assert!((pre_l[99] - 0.6).abs() < 1e-6);

        // Fire closed hat in same choke group -> open hat fades out over ~144 frames (3 ms @ 48 kHz)
        engine.note_on(42, 0.9);
        let mut post_l = vec![0.0_f32; 300];
        let mut post_r = vec![0.0_f32; 300];
        engine.process(&mut post_l, &mut post_r);

        // After short_closed (60 frames) and 3 ms choke ramp (144 frames), total output must be silent!
        for i in 160..300 {
            assert_eq!(post_l[i], 0.0, "expected choked voice silent at frame {i}");
            assert_eq!(post_r[i], 0.0);
        }
    }

    #[test]
    fn hermite_fractional_playback_is_smooth_and_bounded() {
        let mut engine = SampleZoneEngine::new();
        engine.prepare(48_000.0, 256);

        let src: Vec<f32> = (0..512)
            .map(|i| (std::f32::consts::TAU * 440.0 * i as f32 / 48_000.0).sin() * 0.8)
            .collect();
        engine
            .load_zone(60, &src, &src, 0, 512, true, 0, 1.0, 16, 16)
            .unwrap();
        engine.set_zone_pitch_ratio(60, 0.73);
        engine.note_on(60, 0.8);

        let mut out_l = vec![0.0_f32; 800];
        let mut out_r = vec![0.0_f32; 800];
        engine.process(&mut out_l, &mut out_r);
        assert!(out_l.iter().all(|x| x.is_finite() && x.abs() <= 0.85));
        assert_eq!(out_l[0], 0.0); // fade-in starts cleanly at 0
        assert_eq!(out_l[799], 0.0); // finished before frame 799 (512 / 0.73 ~= 702)
    }
}
