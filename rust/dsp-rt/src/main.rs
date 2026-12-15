use std::env;
use std::io::{self, BufRead, Write};
use std::sync::atomic::{AtomicU32, AtomicU64, Ordering};
use std::sync::Arc;
use std::thread;
use std::time::{Duration, Instant};

use cpal::traits::{DeviceTrait, HostTrait, StreamTrait};
use cpal::{FromSample, SampleFormat, SizedSample, Stream, StreamConfig};
use dsp_core::{PolySynth, SpscRingBuffer};

const CHUNK_FRAMES: usize = 64;

#[derive(Clone, Copy, Debug)]
enum EngineCommand {
    NoteOn { note: i32, velocity: f32 },
    NoteOff { note: i32 },
    SetCutoff(f32),
    SetDrive(f32),
    SetSustain(bool),
    AllNotesOff,
    Panic,
}

#[derive(Default)]
struct RtTelemetry {
    callbacks: AtomicU64,
    xruns: AtomicU64,
    last_us: AtomicU32,
    max_us: AtomicU32,
    last_frames: AtomicU32,
}

impl RtTelemetry {
    #[inline]
    fn record(&self, frames: usize, sample_rate: f64, elapsed_us: u32) {
        let budget_us = (frames as f64 / sample_rate) * 1_000_000.0;
        self.callbacks.fetch_add(1, Ordering::Relaxed);
        self.last_frames.store(frames as u32, Ordering::Relaxed);
        self.last_us.store(elapsed_us, Ordering::Relaxed);
        if (elapsed_us as f64) > budget_us {
            self.xruns.fetch_add(1, Ordering::Relaxed);
        }
        self.max_us.fetch_max(elapsed_us, Ordering::Relaxed);
    }
}

#[inline]
fn drain_commands(synth: &mut PolySynth, cmd_queue: &SpscRingBuffer<EngineCommand, 256>) {
    while let Some(cmd) = cmd_queue.pop() {
        match cmd {
            EngineCommand::NoteOn { note, velocity } => synth.note_on(note, velocity),
            EngineCommand::NoteOff { note } => synth.note_off(note),
            EngineCommand::SetCutoff(hz) => {
                let mut p = synth.params();
                p.cutoff_hz = hz;
                synth.set_params(p);
            }
            EngineCommand::SetDrive(drive) => {
                let mut p = synth.params();
                p.drive = drive;
                synth.set_params(p);
            }
            EngineCommand::SetSustain(down) => synth.set_sustain_pedal(down),
            EngineCommand::AllNotesOff => synth.seek_flush(),
            EngineCommand::Panic => synth.panic(),
        }
    }
}

fn build_typed_stream<T>(
    device: &cpal::Device,
    config: &StreamConfig,
    cmd_queue: Arc<SpscRingBuffer<EngineCommand, 256>>,
    telemetry: Arc<RtTelemetry>,
) -> Result<Stream, cpal::BuildStreamError>
where
    T: SizedSample + FromSample<f32>,
{
    let channels = (config.channels as usize).max(1);
    let sample_rate = config.sample_rate.0 as f64;

    let mut synth = PolySynth::new();
    synth.prepare(sample_rate, 2048);

    // Pre-allocated stack-resident planar buffers inside closure: zero heap allocations in callback!
    let mut scratch_l = [0.0_f32; CHUNK_FRAMES];
    let mut scratch_r = [0.0_f32; CHUNK_FRAMES];

    device.build_output_stream(
        config,
        move |data: &mut [T], _: &cpal::OutputCallbackInfo| {
            let t0 = Instant::now();
            drain_commands(&mut synth, &cmd_queue);

            let total_frames = data.len() / channels;
            let mut frame_offset = 0;
            while frame_offset < total_frames {
                let n = CHUNK_FRAMES.min(total_frames - frame_offset);
                synth.process(&mut scratch_l[..n], &mut scratch_r[..n]);

                let out_slice = &mut data[frame_offset * channels..(frame_offset + n) * channels];
                if channels == 1 {
                    for i in 0..n {
                        let mono = 0.5 * (scratch_l[i] + scratch_r[i]);
                        out_slice[i] = T::from_sample(mono);
                    }
                } else {
                    for i in 0..n {
                        let base = i * channels;
                        out_slice[base] = T::from_sample(scratch_l[i]);
                        out_slice[base + 1] = T::from_sample(scratch_r[i]);
                        for ch in 2..channels {
                            out_slice[base + ch] = T::EQUILIBRIUM;
                        }
                    }
                }
                frame_offset += n;
            }

            let elapsed_us = t0.elapsed().as_micros().min(u32::MAX as u128) as u32;
            telemetry.record(total_frames, sample_rate, elapsed_us);
        },
        move |err| {
            eprintln!("[dsp-rt] cpal stream error: {err}");
        },
        None,
    )
}

fn run_headless_self_test(
    reason: &str,
    cmd_queue: &SpscRingBuffer<EngineCommand, 256>,
    telemetry: &RtTelemetry,
) {
    let sample_rate = 48_000.0;
    let block = 256;
    let mut synth = PolySynth::new();
    synth.prepare(sample_rate, block);
    let _ = cmd_queue.push(EngineCommand::NoteOn {
        note: 60,
        velocity: 0.5,
    });
    let _ = cmd_queue.push(EngineCommand::NoteOn {
        note: 64,
        velocity: 0.5,
    });

    let mut out_l = [0.0_f32; 256];
    let mut out_r = [0.0_f32; 256];
    // Simulate ~300 ms of 256-sample callbacks (56 callbacks @ 48 kHz)
    for k in 0..56 {
        if k == 50 {
            let _ = cmd_queue.push(EngineCommand::AllNotesOff);
        }
        let t0 = Instant::now();
        drain_commands(&mut synth, cmd_queue);
        synth.process(&mut out_l, &mut out_r);
        let elapsed_us = t0.elapsed().as_micros().min(u32::MAX as u128) as u32;
        telemetry.record(block, sample_rate, elapsed_us);
    }

    println!(
        "[RT Self-Test] Headless fallback ({reason}) | Callbacks: {} | Block: {} | Last: {} us | Max: {} us | XRUNs: {}",
        telemetry.callbacks.load(Ordering::Relaxed),
        telemetry.last_frames.load(Ordering::Relaxed),
        telemetry.last_us.load(Ordering::Relaxed),
        telemetry.max_us.load(Ordering::Relaxed),
        telemetry.xruns.load(Ordering::Relaxed),
    );
}

fn main() {
    let self_test = env::args().any(|a| a == "--self-test");
    let cmd_queue = Arc::new(SpscRingBuffer::<EngineCommand, 256>::new());
    let telemetry = Arc::new(RtTelemetry::default());

    let host = cpal::default_host();
    let Some(device) = host.default_output_device() else {
        if self_test {
            run_headless_self_test("no default output device", &cmd_queue, &telemetry);
            return;
        }
        eprintln!("No default audio output device available.");
        std::process::exit(1);
    };

    let supported_cfg = match device.default_output_config() {
        Ok(cfg) => cfg,
        Err(e) => {
            if self_test {
                run_headless_self_test(&format!("default_output_config: {e}"), &cmd_queue, &telemetry);
                return;
            }
            eprintln!("Failed to query default output config: {e}");
            std::process::exit(1);
        }
    };

    let sample_format = supported_cfg.sample_format();
    let config: StreamConfig = supported_cfg.into();
    let sample_rate = config.sample_rate.0 as f64;
    let channels = config.channels;

    let stream_res = match sample_format {
        SampleFormat::F32 => build_typed_stream::<f32>(
            &device,
            &config,
            Arc::clone(&cmd_queue),
            Arc::clone(&telemetry),
        ),
        SampleFormat::I16 => build_typed_stream::<i16>(
            &device,
            &config,
            Arc::clone(&cmd_queue),
            Arc::clone(&telemetry),
        ),
        SampleFormat::U16 => build_typed_stream::<u16>(
            &device,
            &config,
            Arc::clone(&cmd_queue),
            Arc::clone(&telemetry),
        ),
        other => {
            if self_test {
                run_headless_self_test(&format!("unsupported format {other:?}"), &cmd_queue, &telemetry);
                return;
            }
            eprintln!("Unsupported cpal sample format: {other:?}");
            std::process::exit(1);
        }
    };

    let stream = match stream_res {
        Ok(s) => s,
        Err(e) => {
            if self_test {
                run_headless_self_test(&format!("build_output_stream: {e}"), &cmd_queue, &telemetry);
                return;
            }
            eprintln!("Failed to build output stream: {e}");
            std::process::exit(1);
        }
    };

    if let Err(e) = stream.play() {
        if self_test {
            run_headless_self_test(&format!("stream.play: {e}"), &cmd_queue, &telemetry);
            return;
        }
        eprintln!("Failed to start audio stream: {e}");
        std::process::exit(1);
    }

    if self_test {
        let _ = cmd_queue.push(EngineCommand::NoteOn {
            note: 60,
            velocity: 0.5,
        });
        let _ = cmd_queue.push(EngineCommand::NoteOn {
            note: 64,
            velocity: 0.5,
        });
        thread::sleep(Duration::from_millis(220));
        let _ = cmd_queue.push(EngineCommand::NoteOff { note: 60 });
        let _ = cmd_queue.push(EngineCommand::NoteOff { note: 64 });
        thread::sleep(Duration::from_millis(80));
        let _ = cmd_queue.push(EngineCommand::Panic);
        thread::sleep(Duration::from_millis(15));
        println!(
            "[RT Self-Test] Backend: cpal ({sample_rate:.0} Hz, {channels} ch) | Callbacks: {} | Block: {} | Last: {} us | Max: {} us | XRUNs: {}",
            telemetry.callbacks.load(Ordering::Relaxed),
            telemetry.last_frames.load(Ordering::Relaxed),
            telemetry.last_us.load(Ordering::Relaxed),
            telemetry.max_us.load(Ordering::Relaxed),
            telemetry.xruns.load(Ordering::Relaxed),
        );
        drop(stream);
        return;
    }

    println!(
        "=== DspLab Standalone Rust cpal Engine ({sample_rate:.0} Hz, {channels} ch, Lock-Free SPSC) ==="
    );
    println!("Commands:");
    println!("  1 = Cmaj7 chord   2 = Amin9 chord   3 = Fmaj7 chord   0 = All Notes Off   p = Panic");
    println!("  [ / ] = Cutoff -/+   d = Toggle Drive (1.5x / 5.0x)   h = Toggle Sustain (CC64)   s = Stats   q = Quit");

    let mut cutoff = 1800.0_f32;
    let mut drive = 1.5_f32;
    let mut sustain = false;
    let stdin = io::stdin();
    let mut lines = stdin.lock().lines();

    loop {
        print!("> ");
        let _ = io::stdout().flush();
        let Some(Ok(line)) = lines.next() else {
            break;
        };
        let cmd = line.trim();
        match cmd {
            "q" => break,
            "1" => {
                let _ = cmd_queue.push(EngineCommand::AllNotesOff);
                for n in [48, 55, 59, 64] {
                    let _ = cmd_queue.push(EngineCommand::NoteOn {
                        note: n,
                        velocity: 0.75,
                    });
                }
            }
            "2" => {
                let _ = cmd_queue.push(EngineCommand::AllNotesOff);
                for n in [45, 52, 55, 59, 64] {
                    let _ = cmd_queue.push(EngineCommand::NoteOn {
                        note: n,
                        velocity: 0.75,
                    });
                }
            }
            "3" => {
                let _ = cmd_queue.push(EngineCommand::AllNotesOff);
                for n in [41, 48, 52, 57] {
                    let _ = cmd_queue.push(EngineCommand::NoteOn {
                        note: n,
                        velocity: 0.75,
                    });
                }
            }
            "0" => {
                let _ = cmd_queue.push(EngineCommand::AllNotesOff);
            }
            "p" => {
                let _ = cmd_queue.push(EngineCommand::Panic);
                println!("Panic -> immediate silence");
            }
            "h" => {
                sustain = !sustain;
                let _ = cmd_queue.push(EngineCommand::SetSustain(sustain));
                println!("CC64 Sustain Pedal -> {}", if sustain { "DOWN" } else { "UP" });
            }
            "[" => {
                cutoff = (cutoff * 0.7).max(120.0);
                let _ = cmd_queue.push(EngineCommand::SetCutoff(cutoff));
                println!("Cutoff -> {cutoff:.1} Hz");
            }
            "]" => {
                cutoff = (cutoff * 1.4).min(16_000.0);
                let _ = cmd_queue.push(EngineCommand::SetCutoff(cutoff));
                println!("Cutoff -> {cutoff:.1} Hz");
            }
            "d" => {
                drive = if drive < 3.0 { 5.0 } else { 1.5 };
                let _ = cmd_queue.push(EngineCommand::SetDrive(drive));
                println!("2x Oversampled Drive -> {drive:.1}x");
            }
            "s" => {
                let frames = telemetry.last_frames.load(Ordering::Relaxed);
                let budget_ms = ((frames as f64) / sample_rate) * 1_000.0;
                println!(
                    "Callbacks: {} | Block: {} ({budget_ms:.2} ms budget) | Last: {} us | Max: {} us | XRUNs: {}",
                    telemetry.callbacks.load(Ordering::Relaxed),
                    frames,
                    telemetry.last_us.load(Ordering::Relaxed),
                    telemetry.max_us.load(Ordering::Relaxed),
                    telemetry.xruns.load(Ordering::Relaxed),
                );
            }
            _ => {}
        }
    }

    drop(stream);
}
