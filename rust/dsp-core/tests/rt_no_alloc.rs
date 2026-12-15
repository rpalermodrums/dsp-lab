use std::alloc::{GlobalAlloc, Layout, System};
use std::cell::Cell;

use dsp_core::{
    FilterType, FixedModMatrix, LadderFilter, ModDest, ModSource, PolySynth, SpectralMode,
    SpscRingBuffer, StftProcessor, TripleBuffer,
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
