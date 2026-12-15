use crate::poly_synth::PolySynth;

pub const MAX_PATTERN_NOTES: usize = 32;
pub const HUMAN_CHANNEL: u8 = 0;
pub const ACCOMPANIMENT_CHANNEL: u8 = 1;
pub const OVERLOAD_SEEK_FLUSH_THRESHOLD: u32 = 512;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct PatternNote {
    pub start_milli_qn: i64,
    pub duration_milli_qn: i64,
    pub midi_note: i32,
    pub velocity: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TransportState {
    pub hardware_frames: u64,
    pub arrangement_milli_qn: i64,
    pub current_bar: i32,
    pub active_pattern_id: u32,
    pub pending_pattern_id: u32,
    pub overload_recoveries: u32,
    pub human_takeover_active: i32,
}

#[derive(Clone, Copy, Debug)]
struct PatternSlot {
    id: u32,
    length_milli_qn: i64,
    num_notes: usize,
    notes: [PatternNote; MAX_PATTERN_NOTES],
    valid: bool,
}

impl Default for PatternSlot {
    fn default() -> Self {
        Self {
            id: 0,
            length_milli_qn: 4000,
            num_notes: 0,
            notes: [PatternNote::default(); MAX_PATTERN_NOTES],
            valid: false,
        }
    }
}

/// Dual-clock musical transport & Gate E9 real-time qualification engine.
///
/// Advances `arrangement_milli_qn` using an exact overflow-free integer rational accumulator
/// (`denom = 60 * sr_int`, `num_accum += bpm_milli`) matching C++ `dsplab::MusicalTransport`
/// sample-for-sample with zero floating-point phase accumulation drift.
pub struct MusicalTransport {
    synth: PolySynth,
    sample_rate: f64,
    sr_int: u64,
    bpm_milli: u64,
    beats_per_bar: i32,
    hardware_frames: u64,
    milli_qn: i64,
    num_accum: u64,
    active: PatternSlot,
    pending: PatternSlot,
    has_pending: bool,
    freshly_activated: bool,
    last_processed_milli_qn: i64,
    held_note_active: [bool; MAX_PATTERN_NOTES],
    held_midi_note: [i32; MAX_PATTERN_NOTES],
    held_end_milli_qn: [i64; MAX_PATTERN_NOTES],
    overload_recoveries: u32,
    human_takeover_active: bool,
}

impl Default for MusicalTransport {
    fn default() -> Self {
        Self::new()
    }
}

impl MusicalTransport {
    pub fn new() -> Self {
        let mut synth = PolySynth::new();
        synth.prepare(48_000.0, 256);
        Self {
            synth,
            sample_rate: 48_000.0,
            sr_int: 48_000,
            bpm_milli: 120_000,
            beats_per_bar: 4,
            hardware_frames: 0,
            milli_qn: 0,
            num_accum: 0,
            active: PatternSlot::default(),
            pending: PatternSlot::default(),
            has_pending: false,
            freshly_activated: false,
            last_processed_milli_qn: -1,
            held_note_active: [false; MAX_PATTERN_NOTES],
            held_midi_note: [0; MAX_PATTERN_NOTES],
            held_end_milli_qn: [0; MAX_PATTERN_NOTES],
            overload_recoveries: 0,
            human_takeover_active: false,
        }
    }

    pub fn prepare(&mut self, sample_rate: f64, max_block_size: usize) {
        let sr = if sample_rate.is_finite() && sample_rate > 0.0 {
            sample_rate
        } else {
            48_000.0
        };
        self.sample_rate = sr;
        let rounded_sr = sr.round() as i64;
        self.sr_int = if rounded_sr > 1 { rounded_sr as u64 } else { 1 };
        self.bpm_milli = 120_000;
        self.beats_per_bar = 4;
        self.synth.prepare(sr, max_block_size);
        self.reset();
    }

    pub fn reset(&mut self) {
        self.synth.reset();
        self.hardware_frames = 0;
        self.milli_qn = 0;
        self.num_accum = 0;
        self.active = PatternSlot::default();
        self.pending = PatternSlot::default();
        self.has_pending = false;
        self.freshly_activated = false;
        self.last_processed_milli_qn = -1;
        self.held_note_active = [false; MAX_PATTERN_NOTES];
        self.held_midi_note = [0; MAX_PATTERN_NOTES];
        self.held_end_milli_qn = [0; MAX_PATTERN_NOTES];
        self.overload_recoveries = 0;
        self.human_takeover_active = false;
    }

    #[inline]
    pub fn set_tempo(&mut self, bpm: f64, beats_per_bar: i32) {
        let safe_bpm = if bpm.is_finite() && bpm > 0.0 {
            bpm.clamp(1.0, 999.0)
        } else {
            120.0
        };
        let rounded_milli = (safe_bpm * 1000.0).round() as i64;
        self.bpm_milli = if rounded_milli > 1 {
            rounded_milli as u64
        } else {
            1
        };
        self.beats_per_bar = beats_per_bar.clamp(1, 64);
    }

    #[inline]
    fn bar_milli_qn(&self) -> i64 {
        (self.beats_per_bar as i64) * 1000
    }

    #[inline]
    fn denom(&self) -> u64 {
        60 * self.sr_int
    }

    #[inline]
    pub fn current_bar(&self) -> i32 {
        (self.milli_qn / self.bar_milli_qn()) as i32
    }

    #[inline]
    fn advance_clock_frames(&mut self, frames: u64) {
        if frames == 0 {
            return;
        }
        self.hardware_frames = self.hardware_frames.wrapping_add(frames);
        let d = self.denom();
        if frames == 1 {
            self.num_accum += self.bpm_milli;
            if self.num_accum >= d {
                self.milli_qn += (self.num_accum / d) as i64;
                self.num_accum %= d;
            }
            return;
        }
        let total_num =
            (self.num_accum as u128) + (frames as u128) * (self.bpm_milli as u128);
        let d128 = d as u128;
        self.milli_qn += (total_num / d128) as i64;
        self.num_accum = (total_num % d128) as u64;
    }

    #[inline]
    fn frames_until_milli_qn(&self, target_milli_qn: i64) -> u64 {
        if target_milli_qn <= self.milli_qn {
            return 1;
        }
        let delta_milli = (target_milli_qn - self.milli_qn) as u128;
        let needed_num = delta_milli * (self.denom() as u128) - (self.num_accum as u128);
        let b128 = self.bpm_milli as u128;
        let frames128 = (needed_num + b128 - 1) / b128;
        if frames128 == 0 {
            1
        } else if frames128 > (u64::MAX as u128) {
            u64::MAX
        } else {
            frames128 as u64
        }
    }

    #[inline]
    fn release_all_pattern_notes(&mut self) {
        for i in 0..MAX_PATTERN_NOTES {
            if self.held_note_active[i] {
                self.synth
                    .note_off_ch(ACCOMPANIMENT_CHANNEL, self.held_midi_note[i]);
                self.held_note_active[i] = false;
                self.held_end_milli_qn[i] = 0;
            }
        }
    }

    #[inline]
    fn release_expired_pattern_notes(&mut self) {
        for i in 0..MAX_PATTERN_NOTES {
            if self.held_note_active[i] && self.milli_qn >= self.held_end_milli_qn[i] {
                self.synth
                    .note_off_ch(ACCOMPANIMENT_CHANNEL, self.held_midi_note[i]);
                self.held_note_active[i] = false;
                self.held_end_milli_qn[i] = 0;
            }
        }
    }

    /// Stages a bounded accompaniment pattern (`notes.len() <= 32`, `length_milli_qn > 0`).
    ///
    /// Activates immediately if no pattern is currently active or `!quantize_to_bar`; otherwise
    /// stages into `pending` for sample-accurate bar-boundary activation inside `process()`.
    pub fn stage_pattern(
        &mut self,
        pattern_id: u32,
        length_milli_qn: i64,
        notes: &[PatternNote],
        quantize_to_bar: bool,
    ) -> Result<(), &'static str> {
        if length_milli_qn <= 0 {
            return Err("length_milli_qn must be > 0");
        }
        if notes.len() > MAX_PATTERN_NOTES {
            return Err("notes exceeds MAX_PATTERN_NOTES (32)");
        }

        let mut slot = PatternSlot {
            id: pattern_id,
            length_milli_qn,
            num_notes: notes.len(),
            notes: [PatternNote::default(); MAX_PATTERN_NOTES],
            valid: true,
        };
        for (i, &src) in notes.iter().enumerate() {
            let mut pn = src;
            pn.midi_note = pn.midi_note.clamp(0, 127);
            pn.velocity = if pn.velocity.is_finite() {
                pn.velocity.clamp(0.0, 1.0)
            } else {
                0.0
            };
            slot.notes[i] = pn;
        }

        if !self.active.valid || !quantize_to_bar {
            self.release_all_pattern_notes();
            self.active = slot;
            self.pending = PatternSlot::default();
            self.has_pending = false;
            self.freshly_activated = true;
        } else {
            self.pending = slot;
            self.has_pending = true;
        }
        Ok(())
    }

    #[inline]
    pub fn human_note_on(&mut self, midi_note: i32, velocity: f32) {
        if !velocity.is_finite() {
            return;
        }
        let clamped_note = midi_note.clamp(0, 127);
        self.synth.note_on_ch(HUMAN_CHANNEL, clamped_note, velocity);
    }

    #[inline]
    pub fn human_note_off(&mut self, midi_note: i32) {
        let clamped_note = midi_note.clamp(0, 127);
        self.synth.note_off_ch(HUMAN_CHANNEL, clamped_note);
    }

    #[inline]
    pub fn set_human_takeover(&mut self, active: bool) {
        self.human_takeover_active = active;
        if active {
            self.release_all_pattern_notes();
            self.freshly_activated = false;
            self.last_processed_milli_qn = self.milli_qn;
        } else {
            self.last_processed_milli_qn = self.milli_qn;
        }
    }

    /// Fault-injected XRUN / callback overload recovery (`Gate E9`):
    /// Advances both hardware frame and rational musical clocks without drift, increments
    /// `overload_recoveries`, releases held channel-1 accompaniment notes, and triggers a
    /// click-free `seek_flush()` when `dropped_frames >= 512`.
    #[inline]
    pub fn notify_overload(&mut self, dropped_frames: u32) {
        self.release_all_pattern_notes();
        let bar_milli = self.bar_milli_qn();
        let prev_bar = self.milli_qn / bar_milli;
        self.advance_clock_frames(dropped_frames as u64);
        let new_bar = self.milli_qn / bar_milli;
        if new_bar > prev_bar && self.has_pending && self.pending.valid {
            self.active = self.pending;
            self.pending = PatternSlot::default();
            self.has_pending = false;
        }
        self.freshly_activated = false;
        self.last_processed_milli_qn = self.milli_qn;
        self.overload_recoveries = self.overload_recoveries.wrapping_add(1);
        if dropped_frames >= OVERLOAD_SEEK_FLUSH_THRESHOLD {
            self.synth.seek_flush();
        }
    }

    #[inline]
    pub fn panic(&mut self) {
        self.synth.panic();
        self.held_note_active = [false; MAX_PATTERN_NOTES];
        self.held_midi_note = [0; MAX_PATTERN_NOTES];
        self.held_end_milli_qn = [0; MAX_PATTERN_NOTES];
        self.freshly_activated = false;
        self.last_processed_milli_qn = self.milli_qn;
    }

    #[inline]
    pub fn state(&self) -> TransportState {
        TransportState {
            hardware_frames: self.hardware_frames,
            arrangement_milli_qn: self.milli_qn,
            current_bar: self.current_bar(),
            active_pattern_id: if self.active.valid { self.active.id } else { 0 },
            pending_pattern_id: if self.has_pending && self.pending.valid {
                self.pending.id
            } else {
                0
            },
            overload_recoveries: self.overload_recoveries,
            human_takeover_active: if self.human_takeover_active { 1 } else { 0 },
        }
    }

    #[inline]
    pub fn synth(&self) -> &PolySynth {
        &self.synth
    }

    #[inline]
    pub fn synth_mut(&mut self) -> &mut PolySynth {
        &mut self.synth
    }

    #[inline]
    fn evaluate_pattern_events_at_current_clock(&mut self) {
        // Pass 1: release expired accompaniment notes first (prevents same-pitch adjacency cutoffs).
        self.release_expired_pattern_notes();

        if !self.active.valid || self.human_takeover_active {
            self.freshly_activated = false;
            self.last_processed_milli_qn = self.milli_qn;
            return;
        }

        let loop_len = self.active.length_milli_qn;
        if loop_len <= 0 || self.active.num_notes == 0 {
            self.freshly_activated = false;
            self.last_processed_milli_qn = self.milli_qn;
            return;
        }

        let loop_base = (self.milli_qn / loop_len) * loop_len;
        let phase = self.milli_qn % loop_len;

        // Pass 2: trigger newly active accompaniment notes on MPE channel 1.
        if self.freshly_activated {
            let num_notes = self.active.num_notes;
            for i in 0..num_notes {
                let pn = self.active.notes[i];
                if pn.start_milli_qn < 0
                    || pn.start_milli_qn >= loop_len
                    || pn.duration_milli_qn <= 0
                    || pn.velocity <= 0.0
                {
                    continue;
                }
                let start = pn.start_milli_qn;
                let end = start + pn.duration_milli_qn.min(loop_len - start);
                if phase >= start && phase < end {
                    if self.held_note_active[i] {
                        self.synth
                            .note_off_ch(ACCOMPANIMENT_CHANNEL, self.held_midi_note[i]);
                    }
                    self.synth
                        .note_on_ch(ACCOMPANIMENT_CHANNEL, pn.midi_note, pn.velocity);
                    self.held_note_active[i] = true;
                    self.held_midi_note[i] = pn.midi_note;
                    self.held_end_milli_qn[i] = loop_base + end;
                }
            }
            self.freshly_activated = false;
            self.last_processed_milli_qn = self.milli_qn;
            return;
        }

        if self.milli_qn > self.last_processed_milli_qn {
            let num_notes = self.active.num_notes;
            for i in 0..num_notes {
                let pn = self.active.notes[i];
                if pn.start_milli_qn < 0
                    || pn.start_milli_qn >= loop_len
                    || pn.duration_milli_qn <= 0
                    || pn.velocity <= 0.0
                {
                    continue;
                }
                let start = pn.start_milli_qn;
                let dur = pn.duration_milli_qn.min(loop_len - start);
                let mut latest_onset = loop_base + start;
                if latest_onset > self.milli_qn {
                    latest_onset -= loop_len;
                }
                if latest_onset >= 0
                    && latest_onset > self.last_processed_milli_qn
                    && self.milli_qn < latest_onset + dur
                {
                    if self.held_note_active[i] {
                        self.synth
                            .note_off_ch(ACCOMPANIMENT_CHANNEL, self.held_midi_note[i]);
                    }
                    self.synth
                        .note_on_ch(ACCOMPANIMENT_CHANNEL, pn.midi_note, pn.velocity);
                    self.held_note_active[i] = true;
                    self.held_midi_note[i] = pn.midi_note;
                    self.held_end_milli_qn[i] = latest_onset + dur;
                }
            }
            self.last_processed_milli_qn = self.milli_qn;
        }
    }

    #[inline]
    fn compute_next_event_milli_qn(&self) -> i64 {
        let mut next_target = i64::MAX;

        if self.has_pending && self.pending.valid {
            let bar_milli = self.bar_milli_qn();
            let next_bar_milli = ((self.milli_qn / bar_milli) + 1) * bar_milli;
            next_target = next_target.min(next_bar_milli);
        }

        for i in 0..MAX_PATTERN_NOTES {
            if self.held_note_active[i] && self.held_end_milli_qn[i] > self.milli_qn {
                next_target = next_target.min(self.held_end_milli_qn[i]);
            }
        }

        if self.active.valid
            && !self.human_takeover_active
            && self.active.length_milli_qn > 0
            && self.active.num_notes > 0
        {
            let loop_len = self.active.length_milli_qn;
            let loop_base = (self.milli_qn / loop_len) * loop_len;
            let phase = self.milli_qn % loop_len;
            next_target = next_target.min(loop_base + loop_len);
            for i in 0..self.active.num_notes {
                let pn = self.active.notes[i];
                if pn.start_milli_qn < 0
                    || pn.start_milli_qn >= loop_len
                    || pn.duration_milli_qn <= 0
                    || pn.velocity <= 0.0
                {
                    continue;
                }
                let start = pn.start_milli_qn;
                let end = start + pn.duration_milli_qn.min(loop_len - start);
                if start > phase {
                    next_target = next_target.min(loop_base + start);
                } else {
                    next_target = next_target.min(loop_base + loop_len + start);
                }
                if end > phase {
                    next_target = next_target.min(loop_base + end);
                }
            }
        }

        next_target
    }

    /// Renders `out_l`/`out_r` with sample-accurate sub-block splitting at exact musical event
    /// and bar-quantized pattern handoff boundaries, with zero heap allocations.
    pub fn process(&mut self, out_l: &mut [f32], out_r: &mut [f32]) {
        let num_frames = out_l.len().min(out_r.len());
        if num_frames == 0 {
            return;
        }

        let mut offset = 0usize;
        while offset < num_frames {
            self.evaluate_pattern_events_at_current_clock();

            let next_target = self.compute_next_event_milli_qn();
            let mut chunk = num_frames - offset;
            if next_target < i64::MAX {
                let frames_to_target = self.frames_until_milli_qn(next_target);
                if frames_to_target < (chunk as u64) {
                    chunk = frames_to_target as usize;
                }
            }

            self.synth.process(
                &mut out_l[offset..offset + chunk],
                &mut out_r[offset..offset + chunk],
            );

            let bar_milli = self.bar_milli_qn();
            let prev_bar = self.milli_qn / bar_milli;
            self.advance_clock_frames(chunk as u64);
            let new_bar = self.milli_qn / bar_milli;

            if new_bar > prev_bar && self.has_pending && self.pending.valid {
                self.release_all_pattern_notes();
                self.active = self.pending;
                self.pending = PatternSlot::default();
                self.has_pending = false;
                self.freshly_activated = true;
            }

            offset += chunk;
        }

        // Release any pattern notes whose exact end landed on the block's final clock tick.
        self.release_expired_pattern_notes();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn zero_rational_clock_drift_over_one_hour_and_prime_blocks() {
        let mut transport = MusicalTransport::new();
        transport.prepare(48_000.0, 257);
        transport.set_tempo(120.0, 4);

        // Verify prime 257-frame stepping over 4 bars (384,000 frames -> exact 16,000 milli_qn, bar 4)
        let mut out_l = [0.0_f32; 257];
        let mut out_r = [0.0_f32; 257];
        let target_frames = 384_000usize;
        let mut rendered = 0usize;
        while rendered < target_frames {
            let chunk = (target_frames - rendered).min(257);
            transport.process(&mut out_l[..chunk], &mut out_r[..chunk]);
            rendered += chunk;
        }
        let st = transport.state();
        assert_eq!(st.hardware_frames, 384_000);
        assert_eq!(st.arrangement_milli_qn, 16_000);
        assert_eq!(st.current_bar, 4);

        // Advance remaining frames to 1 full hour (172,800,000 frames -> exact 7,200,000 milli_qn)
        let remaining_hour = (172_800_000_u64 - st.hardware_frames) as u32;
        transport.notify_overload(remaining_hour);
        let st_hour = transport.state();
        assert_eq!(st_hour.hardware_frames, 172_800_000);
        assert_eq!(st_hour.arrangement_milli_qn, 7_200_000);
        assert_eq!(st_hour.current_bar, 1_800);
    }

    #[test]
    fn mid_block_bar_quantized_handoff_at_exact_frame_96000() {
        let mut transport = MusicalTransport::new();
        transport.prepare(48_000.0, 257);
        transport.set_tempo(120.0, 4);

        let mut baseline = MusicalTransport::new();
        baseline.prepare(48_000.0, 257);
        baseline.set_tempo(120.0, 4);

        let pat1 = [PatternNote {
            start_milli_qn: 0,
            duration_milli_qn: 2000,
            midi_note: 48,
            velocity: 0.85,
        }];
        let pat2 = [PatternNote {
            start_milli_qn: 0,
            duration_milli_qn: 2000,
            midi_note: 72,
            velocity: 0.9,
        }];

        transport.stage_pattern(1, 4000, &pat1, true).unwrap();
        baseline.stage_pattern(1, 4000, &pat1, true).unwrap();
        assert_eq!(transport.state().active_pattern_id, 1);
        assert_eq!(transport.state().pending_pattern_id, 0);

        let mut out_l = [0.0_f32; 257];
        let mut out_r = [0.0_f32; 257];
        let mut base_l = [0.0_f32; 257];
        let mut base_r = [0.0_f32; 257];
        transport.process(&mut out_l, &mut out_r);
        baseline.process(&mut base_l, &mut base_r);

        // Stage pattern 2 quantized to next bar boundary (frame 96,000) on `transport` only
        transport.stage_pattern(2, 4000, &pat2, true).unwrap();
        assert_eq!(transport.state().active_pattern_id, 1);
        assert_eq!(transport.state().pending_pattern_id, 2);

        // Process in irregular 257-frame blocks up to block 373 (95,861..96,118)
        let mut total = 257usize;
        while total + 257 <= 95_861 {
            transport.process(&mut out_l, &mut out_r);
            baseline.process(&mut base_l, &mut base_r);
            total += 257;
            assert_eq!(transport.state().active_pattern_id, 1);
            assert_eq!(transport.state().pending_pattern_id, 2);
        }
        assert_eq!(total, 95_861);

        // Render the 257-frame prime block crossing exact global frame 96,000 (local offset 139)
        transport.process(&mut out_l, &mut out_r);
        baseline.process(&mut base_l, &mut base_r);
        let st = transport.state();
        assert_eq!(st.hardware_frames, 96_118);
        assert_eq!(st.current_bar, 1);
        assert_eq!(st.active_pattern_id, 2);
        assert_eq!(st.pending_pattern_id, 0);

        // Frames [0..139) (global 95,861..96,000) MUST be bit-identical to unswitched baseline,
        // and frames [139..257) MUST diverge immediately because pattern 2 (MIDI 72) replaces pattern 1 (MIDI 48)!
        for i in 0..139 {
            assert_eq!(
                out_l[i].to_bits(),
                base_l[i].to_bits(),
                "switched early before bar boundary at local index {i}"
            );
        }
        let post_diff = (139..257)
            .map(|i| (out_l[i] - base_l[i]).abs())
            .fold(0.0_f32, f32::max);
        assert!(
            post_diff > 1e-4,
            "pattern 2 must diverge starting at exact bar boundary offset 139, got max diff {post_diff}"
        );
    }

    #[test]
    fn human_takeover_mutes_channel1_while_preserving_channel0_and_e9_recovery() {
        let mut transport = MusicalTransport::new();
        transport.prepare(48_000.0, 256);
        transport.set_tempo(120.0, 4);

        let pat = [PatternNote {
            start_milli_qn: 0,
            duration_milli_qn: 4000,
            midi_note: 52,
            velocity: 0.85,
        }];
        transport.stage_pattern(10, 4000, &pat, false).unwrap();

        let mut l = [0.0_f32; 256];
        let mut r = [0.0_f32; 256];
        for _ in 0..8 {
            transport.process(&mut l, &mut r);
        }
        assert!(l.iter().any(|&x| x.abs() > 1e-3));

        // Activate human takeover -> releases ch-1 accompaniment and suppresses future loop triggers
        transport.set_human_takeover(true);
        assert_eq!(transport.state().human_takeover_active, 1);
        // Advance past release + stereo delay tail AND across bar 1 boundary (frame 96,000)
        for _ in 0..420 {
            transport.process(&mut l, &mut r);
        }
        assert!(transport.state().current_bar >= 1);
        let silent_accompaniment_peak = l.iter().fold(0.0_f32, |a, &x| a.max(x.abs()));
        assert!(
            silent_accompaniment_peak < 1e-4,
            "accompaniment must stay silenced under takeover (even across bar downbeat), got {silent_accompaniment_peak}"
        );

        // Play live human note on channel 0 while takeover is active -> clearly audible!
        transport.human_note_on(67, 0.9);
        for _ in 0..8 {
            transport.process(&mut l, &mut r);
        }
        let human_peak = l.iter().fold(0.0_f32, |a, &x| a.max(x.abs()));
        assert!(human_peak > 1e-2, "human note must sound during takeover, got {human_peak}");

        // Fault-injected XRUN overload (1024 frames >= 512 -> seek_flush, finite click-free)
        let before_frames = transport.state().hardware_frames;
        transport.notify_overload(1024);
        let after_st = transport.state();
        assert_eq!(after_st.hardware_frames, before_frames + 1024);
        assert_eq!(after_st.overload_recoveries, 1);
        transport.process(&mut l, &mut r);
        assert!(l.iter().all(|x| x.is_finite()) && r.iter().all(|x| x.is_finite()));

        // Panic immediately zeroes all synth output
        transport.human_note_off(67);
        transport.panic();
        transport.process(&mut l, &mut r);
        assert!(l.iter().all(|&x| x == 0.0) && r.iter().all(|&x| x == 0.0));
    }
}
