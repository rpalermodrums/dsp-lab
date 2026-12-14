from __future__ import annotations

import math
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from dsplab_py import ParamId, PolySynthEngine


def render_chord(backend: str, frames: int = 4096):
    with PolySynthEngine(sample_rate=48_000.0, max_block_size=512, backend=backend) as eng:
        eng.set_param(ParamId.CUTOFF_HZ, 1600.0)
        eng.set_param(ParamId.RESONANCE_Q, 1.8)
        eng.set_param(ParamId.DRIVE, 2.0)
        for note in (48, 55, 59, 64):
            eng.note_on(note, 0.75)
        return eng.process(frames)


def main() -> None:
    rust_l, rust_r = render_chord("rust")
    cpp_l, cpp_r = render_chord("cpp")

    assert len(rust_l) == len(cpp_l) == 4096
    max_diff = 0.0
    rust_energy = 0.0
    for i in range(len(rust_l)):
        assert math.isfinite(rust_l[i]) and math.isfinite(rust_r[i])
        assert math.isfinite(cpp_l[i]) and math.isfinite(cpp_r[i])
        rust_energy += rust_l[i] * rust_l[i]
        max_diff = max(max_diff, abs(rust_l[i] - cpp_l[i]), abs(rust_r[i] - cpp_r[i]))

    assert rust_energy > 1.0, f"Expected audible synth energy, got {rust_energy}"
    assert max_diff < 1e-4, f"C++ vs Rust parity diverged! max_diff={max_diff}"
    print(f"[PASS] Python FFI adapter verified both C++ and Rust backends.")
    print(f"       4096-frame 4-voice chord C++ vs Rust max sample diff = {max_diff:.2e}")


if __name__ == "__main__":
    main()
