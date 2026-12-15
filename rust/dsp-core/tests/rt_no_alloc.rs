use std::alloc::{GlobalAlloc, Layout, System};
use std::cell::Cell;

use dsp_core::{
    param_norm_to_phys, param_phys_to_norm, DspEffectProcessor, DspNode, FdnReverb8, FilterType,
    FixedModMatrix, KarplusStrongString, LadderFilter, LookaheadCompressorLimiter, ModDest,
    ModSource, MusicalTransport, PatternNote, PolySynth, SampleZoneEngine, ScheduledEvent, Series,
    SpectralMode, SpscRingBuffer, StereoChorus, StereoPhaser, StftProcessor, SvfMode, TptSvf,
    TripleBuffer, WdfDiodeClipper, EVT_CH_EXPR, EVT_NOTE_OFF_CH, EVT_NOTE_ON_CH, EVT_PARAM_SET,
    EVT_SEEK_FLUSH, EVT_SUSTAIN, FX_BYPASS_CHORUS, FX_BYPASS_COMP_LIMITER, FX_BYPASS_FDN_REVERB,
    FX_BYPASS_PHASER, PARAM_COUNT,
};

struct CountingAlloc;

thread_local! {
    static TRACKING: Cell<bool> = const { Cell::new(false) };
    static ALLOC_COUNT: Cell<usize> = const { Cell::new(0) };
    static REALLOC_COUNT: Cell<usize> = const { Cell::new(0) };
}

#[global_allocator]
static GLOBAL: CountingAlloc = CountingAlloc;

unsafe impl GlobalAlloc for CountingAlloc {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        let _ = TRACKING.try_with(|t| {
            if t.get() {
                let _ = ALLOC_COUNT.try_with(|c| c.set(c.get() + 1));
            }
        });
        System.alloc(layout)
    }

    unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
        System.dealloc(ptr, layout)
    }

    unsafe fn alloc_zeroed(&self, layout: Layout) -> *mut u8 {
        let _ = TRACKING.try_with(|t| {
            if t.get() {
                let _ = ALLOC_COUNT.try_with(|c| c.set(c.get() + 1));
            }
        });
        System.alloc_zeroed(layout)
    }

    unsafe fn realloc(&self, ptr: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
        let _ = TRACKING.try_with(|t| {
            if t.get() {
                let _ = REALLOC_COUNT.try_with(|c| c.set(c.get() + 1));
            }
        });
        System.realloc(ptr, layout, new_size)
    }
}

fn assert_no_alloc<F: FnOnce()>(label: &str, f: F) {
    ALLOC_COUNT.with(|c| c.set(0));
    REALLOC_COUNT.with(|c| c.set(0));
    TRACKING.with(|t| t.set(true));
    f();
    TRACKING.with(|t| t.set(false));
    let allocs = ALLOC_COUNT.with(|c| c.get());
    let reallocs = REALLOC_COUNT.with(|c| c.get());
    assert_eq!(
        allocs + reallocs,
        0,
        "RT-safety violation in {label}: {allocs} allocs, {reallocs} reallocs"
    );
}

#[test]
fn rt_counting_allocator_detects_allocations() {
    ALLOC_COUNT.with(|c| c.set(0));
    TRACKING.with(|t| t.set(true));
    let v: Vec<u8> = Vec::with_capacity(64);
    std::hint::black_box(&v);
    TRACKING.with(|t| t.set(false));
    assert!(
        ALLOC_COUNT.with(|c| c.get()) >= 1,
        "counting allocator failed to observe heap allocation"
    );
}

#[test]
fn rt_poly_synth_svf_and_ladder_zero_alloc() {
    let mut synth = PolySynth::new();
    synth.prepare(48_000.0, 256);

    let mut out_l = [0.0_f32; 256];
    let mut out_r = [0.0_f32; 256];
    let mut params = synth.params();

    assert_no_alloc("PolySynth SVF note_on/note_off/set_params/process", || {
        for note in 60..70 {
            synth.note_on(note, 0.8);
        }
        for i in 0..8 {
            params.cutoff_hz = 600.0 + (i as f32) * 250.0;
            params.resonance_q = 1.0 + (i as f32) * 0.5;
            synth.set_params(params);
            synth.process(&mut out_l, &mut out_r);
        }
        for note in 60..70 {
            synth.note_off(note);
        }
        synth.process(&mut out_l, &mut out_r);
    });

    params.filter_type = FilterType::Ladder24dB;
    assert_no_alloc("PolySynth Ladder24dB set_params/note_on/process", || {
        synth.set_params(params);
        for note in 48..58 {
            synth.note_on(note, 0.75);
        }
        for _ in 0..8 {
            synth.process(&mut out_l, &mut out_r);
        }
        for note in 48..58 {
            synth.note_off(note);
        }
        synth.process(&mut out_l, &mut out_r);
    });
}

#[test]
fn rt_ladder_filter_and_mod_matrix_zero_alloc() {
    let mut ladder = LadderFilter::default();
    ladder.prepare(48_000.0);
    let mut matrix: FixedModMatrix<8> = FixedModMatrix::new();
    matrix.set_slot(0, ModSource::Env, ModDest::Cutoff, 0.5);
    matrix.set_slot(1, ModSource::Lfo, ModDest::Resonance, 0.25);

    let mut acc = 0.0_f32;
    assert_no_alloc("LadderFilter::process_sample + FixedModMatrix::evaluate_dest", || {
        for i in 0..2048 {
            let env = (i as f32 / 2048.0).min(1.0);
            let lfo = ((i as f32) * 0.01).sin();
            let cutoff_mod = matrix.evaluate_dest(ModDest::Cutoff, env, lfo, 0.8);
            let res_mod = matrix.evaluate_dest(ModDest::Resonance, env, lfo, 0.8);
            ladder.set_params(800.0 + cutoff_mod * 1200.0, (0.3 + res_mod).clamp(0.0, 1.0));
            let x = if i % 64 == 0 { 0.5 } else { 0.0 };
            acc += ladder.process_sample(x);
        }
    });
    assert!(acc.is_finite());
}

#[test]
fn rt_stft_processor_zero_alloc() {
    let mut stft = StftProcessor::new();
    let mut block = [0.0_f32; 256];
    for (i, s) in block.iter_mut().enumerate() {
        *s = ((i as f32) * 0.1).sin() * 0.5;
    }

    assert_no_alloc("StftProcessor::process_block (all modes)", || {
        for mode in [
            SpectralMode::Bypass,
            SpectralMode::Gate,
            SpectralMode::Freeze,
            SpectralMode::Robotize,
        ] {
            stft.set_mode(mode);
            stft.set_threshold(0.2);
            stft.set_mix(0.8);
            for _ in 0..6 {
                stft.process_block(&mut block);
            }
        }
    });
}

#[test]
fn rt_unison_poly_synth_zero_alloc() {
    let mut synth = PolySynth::new();
    synth.prepare(48_000.0, 256);

    let mut params = synth.params();
    params.unison_voices = 5;
    params.unison_detune_cents = 18.0;
    synth.set_params(params);

    let mut out_l = [0.0_f32; 256];
    let mut out_r = [0.0_f32; 256];

    assert_no_alloc("PolySynth 5-voice unison process + process_chunked", || {
        for note in [48, 55, 60, 64, 67] {
            synth.note_on(note, 0.8);
        }
        for i in 0..6 {
            params.unison_detune_cents = 10.0 + (i as f32) * 5.0;
            synth.set_params(params);
            synth.process(&mut out_l, &mut out_r);
            synth.process_chunked(&mut out_l, &mut out_r);
        }
        for note in [48, 55, 60, 64, 67] {
            synth.note_off(note);
        }
        synth.process_chunked(&mut out_l, &mut out_r);
    });
}

#[test]
fn rt_spsc_ring_buffer_and_triple_buffer_zero_alloc() {
    let rb: SpscRingBuffer<f32, 64> = SpscRingBuffer::new();
    let tb: TripleBuffer<[f32; 16]> = TripleBuffer::new([0.0_f32; 16]);
    let src = [0.25_f32; 16];
    let mut dst = [0.0_f32; 16];

    assert_no_alloc("SpscRingBuffer push/pop/slice", || {
        for i in 0..128 {
            let _ = rb.push(i as f32);
            let _ = rb.pop();
        }
        for _ in 0..16 {
            let pushed = rb.push_slice(&src);
            let popped = rb.pop_slice(&mut dst[..pushed]);
            assert_eq!(pushed, popped);
        }
    });

    assert_no_alloc("TripleBuffer write/update/latest/with_latest", || {
        for i in 0..64 {
            tb.write([i as f32; 16]);
            let snap = tb.latest();
            assert_eq!(snap[0], i as f32);
            tb.update(|buf| buf[0] = (i + 1) as f32);
            let v = tb.with_latest(|buf| buf[0]);
            assert_eq!(v, (i + 1) as f32);
        }
    });
}

#[test]
fn rt_wdf_clipper_zero_alloc() {
    let mut wdf = WdfDiodeClipper::new();
    wdf.prepare(48_000.0);
    wdf.set_drive(8.0);
    wdf.set_cutoff(4_000.0);

    let mut acc = 0.0_f32;
    assert_no_alloc("WdfDiodeClipper set_drive/set_cutoff/process_sample", || {
        for i in 0..2048 {
            if i % 256 == 0 {
                wdf.set_drive(4.0 + (i as f32 / 256.0));
                wdf.set_cutoff(2_000.0 + (i as f32));
            }
            let x = ((i as f32) * 0.07).sin();
            acc += wdf.process_sample(x);
        }
    });
    assert!(acc.is_finite());
}

#[test]
fn rt_karplus_strong_zero_alloc() {
    let mut ks = KarplusStrongString::new();
    ks.prepare(48_000.0);

    let mut acc = 0.0_f32;
    assert_no_alloc("KarplusStrongString pluck/process_sample", || {
        ks.pluck(220.0, 0.85);
        for _ in 0..2048 {
            acc += ks.process_sample();
        }
        ks.pluck(330.0, 0.75);
        for _ in 0..2048 {
            acc += ks.process_sample();
        }
    });
    assert!(acc.is_finite());
}

#[test]
fn rt_series_svf_wdf_zero_alloc() {
    let mut svf = TptSvf::default();
    svf.set_mode(SvfMode::Lowpass);
    svf.set_params(1_800.0, 1.4);
    let mut wdf = WdfDiodeClipper::new();
    wdf.set_drive(6.0);
    wdf.set_cutoff(6_000.0);

    let mut chain = Series::new(svf, wdf);
    chain.prepare(48_000.0);

    let mut buf = [0.0_f32; 256];
    for (i, s) in buf.iter_mut().enumerate() {
        *s = ((i as f32) * 0.05).sin() * 0.8;
    }

    assert_no_alloc("Series<TptSvf, WdfDiodeClipper>::process_block", || {
        for _ in 0..16 {
            chain.process_block(&mut buf);
        }
    });
    assert!(buf.iter().all(|x| x.is_finite()));
}

#[test]
fn rt_mpe_note_expression_zero_alloc() {
    let mut synth = PolySynth::new();
    synth.prepare(48_000.0, 256);

    let mut out_l = [0.0_f32; 256];
    let mut out_r = [0.0_f32; 256];

    assert_no_alloc("PolySynth MPE set_note_expression + process", || {
        synth.note_on(60, 0.8);
        synth.note_on(64, 0.75);
        for i in 0..8 {
            let bend = -2.0 + (i as f32) * 0.5;
            let timbre = -0.5 + (i as f32) * 0.15;
            let pressure = (i as f32) * 0.12;
            synth.set_note_expression(60, bend, timbre, pressure);
            synth.set_note_expression(64, -bend * 0.5, -timbre, pressure * 0.5);
            synth.process(&mut out_l, &mut out_r);
        }
        synth.note_off(60);
        synth.note_off(64);
        synth.process(&mut out_l, &mut out_r);
    });
    assert!(out_l.iter().all(|x| x.is_finite()));
    assert!(out_r.iter().all(|x| x.is_finite()));
}

#[test]
fn rt_poly_synth_voice_steal_sustain_and_seek_flush_zero_alloc() {
    let mut synth = PolySynth::new();
    synth.prepare(48_000.0, 256);

    let mut out_l = [0.0_f32; 256];
    let mut out_r = [0.0_f32; 256];

    assert_no_alloc("PolySynth voice-steal crossfade + CC64 sustain + seek_flush + panic", || {
        synth.set_sustain_pedal(true);
        // Fill 8 voices and hold via CC64 sustain
        for n in 60..68 {
            synth.note_on(n, 0.85);
        }
        synth.process(&mut out_l, &mut out_r);
        for n in 60..68 {
            synth.note_off(n);
        }
        synth.process(&mut out_l, &mut out_r);

        // Steal all 8 sustained voices (triggers 3 ms fast-kill ramps)
        for n in 72..80 {
            synth.note_on(n, 0.9);
        }
        synth.process(&mut out_l, &mut out_r);

        // Release pedal and flush seek
        synth.set_sustain_pedal(false);
        synth.seek_flush();
        synth.process(&mut out_l, &mut out_r);

        // Retrigger during/after flush and panic
        synth.note_on(60, 0.8);
        synth.process(&mut out_l, &mut out_r);
        synth.panic();
        synth.process(&mut out_l, &mut out_r);
    });
    assert!(out_l.iter().all(|&x| x == 0.0));
    assert!(out_r.iter().all(|&x| x == 0.0));
}

#[test]
fn rt_fdn_reverb_chorus_limiter_and_fx_processor_zero_alloc() {
    let mut reverb = FdnReverb8::new();
    reverb.prepare(48_000.0);
    let mut chorus = StereoChorus::new();
    chorus.prepare(48_000.0);
    let mut phaser = StereoPhaser::new();
    phaser.prepare(48_000.0);
    let mut limiter = LookaheadCompressorLimiter::new();
    limiter.prepare(48_000.0);
    let mut fx = DspEffectProcessor::new();
    fx.prepare(48_000.0, 256);

    let mut in_l = [0.0_f32; 256];
    let mut in_r = [0.0_f32; 256];
    for i in 0..256 {
        in_l[i] = ((i as f32) * 0.09).sin() * 1.4;
        in_r[i] = ((i as f32) * 0.11).cos() * 1.4;
    }
    let mut out_l = [0.0_f32; 256];
    let mut out_r = [0.0_f32; 256];

    assert_no_alloc("FdnReverb8::process_stereo + DspNode::process_block", || {
        reverb.set_mix(0.4);
        reverb.set_decay(0.86);
        reverb.set_damping(0.35);
        for _ in 0..8 {
            reverb.process_stereo(&in_l, &in_r, &mut out_l, &mut out_r);
            reverb.process_block(&mut out_l);
        }
    });

    assert_no_alloc("StereoChorus & StereoPhaser::process_stereo", || {
        chorus.set_mix(0.35);
        phaser.set_mix(0.3);
        for _ in 0..8 {
            chorus.process_stereo(&in_l, &in_r, &mut out_l, &mut out_r);
            phaser.process_stereo_in_place(&mut out_l, &mut out_r);
        }
    });

    assert_no_alloc("LookaheadCompressorLimiter::process_stereo + sidechain", || {
        limiter.set_threshold_db(-14.0);
        limiter.set_ratio(6.0);
        limiter.set_ceiling_db(-0.5);
        for _ in 0..8 {
            limiter.process_stereo(&in_l, &in_r, &mut out_l, &mut out_r);
            limiter.process_stereo_sidechain(&in_l, &in_r, &in_r, &in_l, &mut out_l, &mut out_r);
        }
    });

    assert_no_alloc("DspEffectProcessor::set_param + process", || {
        for pid in 0..8 {
            fx.set_param(pid, 0.3);
        }
        fx.set_param(2, -12.0);
        fx.set_param(3, 4.0);
        fx.set_param(4, -0.5);
        for _ in 0..8 {
            fx.process(&in_l, &in_r, &mut out_l, &mut out_r);
        }
    });

    assert!(out_l.iter().all(|x| x.is_finite()));
    assert!(out_r.iter().all(|x| x.is_finite()));
}

#[test]
fn rt_sample_zone_engine_note_on_choke_and_process_zero_alloc() {
    let mut sampler = SampleZoneEngine::new();
    sampler.prepare(48_000.0, 256);

    let pcm_a: Vec<f32> = (0..2048).map(|i| ((i as f32) * 0.08).sin() * 0.7).collect();
    let pcm_b: Vec<f32> = (0..512).map(|i| ((i as f32) * 0.19).sin() * 0.5).collect();

    sampler
        .load_zone(36, &pcm_a, &pcm_a, 0, 2048, true, 0, 0.0, 0, 0)
        .unwrap();
    sampler
        .load_zone(46, &pcm_a, &pcm_a, 100, 1900, true, 1, 0.5, 16, 16)
        .unwrap();
    sampler
        .load_zone(42, &pcm_b, &pcm_b, 0, 512, false, 1, 1.0, 0, 8)
        .unwrap();
    sampler.set_zone_pitch_ratio(46, 1.05);

    let mut out_l = [0.0_f32; 256];
    let mut out_r = [0.0_f32; 256];

    assert_no_alloc("SampleZoneEngine note_on + choke + note_off + process", || {
        for _ in 0..6 {
            sampler.note_on(36, 0.8);
            sampler.note_on(46, 0.9);
            sampler.process(&mut out_l, &mut out_r);
            // Choke open hat (46) with closed hat (42) in choke group 1
            sampler.note_on(42, 0.75);
            sampler.process(&mut out_l, &mut out_r);
            sampler.note_off(42);
            sampler.process(&mut out_l, &mut out_r);
        }
    });

    assert!(out_l.iter().all(|x| x.is_finite()));
    assert!(out_r.iter().all(|x| x.is_finite()));
}

#[test]
fn rt_wave6_glassbox_mpe_ch_events_snapshots_zero_alloc() {
    let mut synth = PolySynth::new();
    synth.prepare(48_000.0, 512);
    let mut synth2 = PolySynth::new();
    synth2.prepare(48_000.0, 512);

    let mut out_l = [0.0_f32; 512];
    let mut out_r = [0.0_f32; 512];

    let events = [
        ScheduledEvent {
            frame_offset: 0,
            kind: EVT_SUSTAIN,
            channel: 0,
            int_arg: 1,
            f0: 0.0,
            f1: 0.0,
            f2: 0.0,
        },
        ScheduledEvent {
            frame_offset: 0,
            kind: EVT_NOTE_ON_CH,
            channel: 2,
            int_arg: 60,
            f0: 0.85,
            f1: 0.0,
            f2: 0.0,
        },
        ScheduledEvent {
            frame_offset: 0,
            kind: EVT_NOTE_ON_CH,
            channel: 3,
            int_arg: 60,
            f0: 0.85,
            f1: 0.0,
            f2: 0.0,
        },
        ScheduledEvent {
            frame_offset: 32,
            kind: EVT_CH_EXPR,
            channel: 2,
            int_arg: 0,
            f0: 0.25,
            f1: 0.4,
            f2: 0.6,
        },
        ScheduledEvent {
            frame_offset: 64,
            kind: EVT_CH_EXPR,
            channel: 3,
            int_arg: 0,
            f0: -0.25,
            f1: -0.3,
            f2: 0.3,
        },
        ScheduledEvent {
            frame_offset: 128,
            kind: EVT_PARAM_SET,
            channel: 0,
            int_arg: 1,
            f0: 2800.0,
            f1: 0.0,
            f2: 0.0,
        },
        ScheduledEvent {
            frame_offset: 256,
            kind: EVT_NOTE_OFF_CH,
            channel: 2,
            int_arg: 60,
            f0: 0.0,
            f1: 0.0,
            f2: 0.0,
        },
        ScheduledEvent {
            frame_offset: 384,
            kind: EVT_SEEK_FLUSH,
            channel: 0,
            int_arg: 0,
            f0: 0.0,
            f1: 0.0,
            f2: 0.0,
        },
    ];

    assert_no_alloc(
        "PolySynth param_map + note_on_ch + set_ch_expression + export/import_snapshot + render_events",
        || {
            for pid in 0..PARAM_COUNT {
                let phys = param_norm_to_phys(pid, 0.5);
                let _norm = param_phys_to_norm(pid, phys);
                synth.set_param_by_id(pid, phys);
                let _readback = synth.get_param_by_id(pid);
            }

            let snap = synth.export_snapshot();
            synth2.import_snapshot(&snap);

            synth.note_on_ch(2, 60, 0.8);
            synth.note_on_ch(3, 60, 0.8);
            synth.set_ch_expression(2, 0.25, 0.2, 0.4);
            synth.set_ch_expression(3, -0.25, -0.2, 0.3);
            synth.process(&mut out_l, &mut out_r);
            synth.note_off_ch(2, 60);
            synth.note_off_ch(3, 60);
            synth.process(&mut out_l, &mut out_r);

            synth2.render_events(&events, &mut out_l, &mut out_r);
        },
    );

    assert!(out_l.iter().all(|x| x.is_finite()));
    assert!(out_r.iter().all(|x| x.is_finite()));
}

#[test]
fn rt_wave6_fx_dynamic_bypass_mask_zero_alloc() {
    let mut fx = DspEffectProcessor::new();
    fx.prepare(48_000.0, 256);

    let mut in_l = [0.0_f32; 256];
    let mut in_r = [0.0_f32; 256];
    for i in 0..256 {
        in_l[i] = ((i as f32) * 0.1).sin() * 0.9;
        in_r[i] = ((i as f32) * 0.13).cos() * 0.9;
    }
    let mut out_l = [0.0_f32; 256];
    let mut out_r = [0.0_f32; 256];

    let masks = [
        0,
        FX_BYPASS_CHORUS,
        FX_BYPASS_CHORUS | FX_BYPASS_PHASER,
        FX_BYPASS_COMP_LIMITER,
        FX_BYPASS_COMP_LIMITER | FX_BYPASS_FDN_REVERB,
        FX_BYPASS_CHORUS | FX_BYPASS_PHASER | FX_BYPASS_COMP_LIMITER | FX_BYPASS_FDN_REVERB,
        0,
    ];

    assert_no_alloc("DspEffectProcessor::set_bypass_mask + latency/tail + process", || {
        for &m in &masks {
            fx.set_bypass_mask(m);
            assert_eq!(fx.get_bypass_mask(), m);
            let _lat = fx.latency_samples();
            let _tail = fx.tail_samples();
            fx.process(&in_l, &in_r, &mut out_l, &mut out_r);
        }
    });

    assert!(out_l.iter().all(|x| x.is_finite()));
    assert!(out_r.iter().all(|x| x.is_finite()));
}

#[test]
fn rt_wave7_musical_transport_and_gate_e9_zero_alloc() {
    let mut transport = MusicalTransport::new();
    transport.prepare(48_000.0, 257);

    let pat1 = [
        PatternNote {
            start_milli_qn: 0,
            duration_milli_qn: 1000,
            midi_note: 48,
            velocity: 0.85,
        },
        PatternNote {
            start_milli_qn: 1000,
            duration_milli_qn: 1000,
            midi_note: 55,
            velocity: 0.8,
        },
        PatternNote {
            start_milli_qn: 2000,
            duration_milli_qn: 1000,
            midi_note: 60,
            velocity: 0.8,
        },
        PatternNote {
            start_milli_qn: 3000,
            duration_milli_qn: 1000,
            midi_note: 64,
            velocity: 0.8,
        },
    ];
    let pat2 = [
        PatternNote {
            start_milli_qn: 0,
            duration_milli_qn: 2000,
            midi_note: 50,
            velocity: 0.9,
        },
        PatternNote {
            start_milli_qn: 2000,
            duration_milli_qn: 2000,
            midi_note: 57,
            velocity: 0.85,
        },
    ];

    let mut out_l = [0.0_f32; 257];
    let mut out_r = [0.0_f32; 257];

    assert_no_alloc(
        "MusicalTransport stage_pattern + mid-block bar handoff + human_note_on/off + takeover + notify_overload + panic",
        || {
            transport.set_tempo(120.0, 4);
            transport.stage_pattern(1, 4000, &pat1, true).unwrap();
            transport.process(&mut out_l, &mut out_r);

            // Stage bar-quantized pending pattern 2 and advance across exact bar boundary (frame 96,000)
            // using irregular 257-frame prime callback blocks so handoff splits mid-block!
            transport.stage_pattern(2, 4000, &pat2, true).unwrap();
            let mut frames = 257usize;
            while frames < 96_500 {
                transport.process(&mut out_l, &mut out_r);
                frames += 257;
            }
            assert_eq!(transport.state().active_pattern_id, 2);
            assert_eq!(transport.state().pending_pattern_id, 0);

            // Live human notes on channel 0 + human takeover suppressing channel 1
            transport.human_note_on(60, 0.85);
            transport.human_note_on(64, 0.8);
            transport.process(&mut out_l, &mut out_r);

            transport.set_human_takeover(true);
            transport.process(&mut out_l, &mut out_r);
            transport.set_human_takeover(false);
            transport.process(&mut out_l, &mut out_r);

            // Immediate unquantized pattern switch
            transport.stage_pattern(3, 4000, &pat1, false).unwrap();
            transport.process(&mut out_l, &mut out_r);

            // Fault-injected XRUN / overload recovery (< 512 and >= 512 seek_flush paths)
            transport.notify_overload(128);
            transport.process(&mut out_l, &mut out_r);
            transport.notify_overload(1024);
            transport.process(&mut out_l, &mut out_r);

            transport.human_note_off(60);
            transport.human_note_off(64);
            transport.panic();
            transport.process(&mut out_l, &mut out_r);
        },
    );

    assert!(out_l.iter().all(|&x| x == 0.0));
    assert!(out_r.iter().all(|&x| x == 0.0));
}
