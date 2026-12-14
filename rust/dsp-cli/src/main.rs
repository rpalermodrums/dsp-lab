use std::time::Instant;

use dsp_core::{normalize_stereo_peak, PolySynth};

fn main() {
    let sr = 48_000.0;
    let render_seconds = 30.0;
    let total_frames = (sr * render_seconds) as usize;
    let block = 512;

    let mut synth = PolySynth::new();
    synth.prepare(sr, block);
    for note in [48, 52, 55, 59, 62, 67, 71, 76] {
        synth.note_on(note, 0.7);
    }

    let mut out_l = vec![0.0_f32; total_frames];
    let mut out_r = vec![0.0_f32; total_frames];

    let t0 = Instant::now();
    let mut pos = 0;
    while pos < total_frames {
        let n = block.min(total_frames - pos);
        synth.process(&mut out_l[pos..pos + n], &mut out_r[pos..pos + n]);
        pos += n;
    }
    let elapsed_ms = t0.elapsed().as_secs_f64() * 1000.0;
    let speedup = (render_seconds * 1000.0) / elapsed_ms;
    let est_rt_load_pct = 100.0 / speedup;
    let norm_gain = normalize_stereo_peak(&mut out_l, &mut out_r, -1.0);

    println!("=== Phase 3: Rust dsp-core Offline Throughput (30.0s, 8 voices @ 48 kHz) ===");
    println!("    Elapsed time         : {elapsed_ms:.2} ms");
    println!("    Offline speedup      : {speedup:.2}x real-time");
    println!("    Est. RT CPU load     : {est_rt_load_pct:.2}% of a 128-sample (2.67 ms) budget");
    println!("    2-Pass Normalization : applied {norm_gain:.3}x linear gain to hit -1.0 dBFS");
}
