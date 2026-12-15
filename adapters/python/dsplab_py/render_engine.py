from __future__ import annotations

import array
import math
from pathlib import Path
from typing import Any, Callable, Iterable, Literal, Mapping, Sequence, Union

from .engine import PRESET_PARAM_MAP, ParamId, PolySynthEngine, _coerce_param_value

MidiEvent = Union[
    tuple[float, Literal["on", "off"], int, float],
    tuple[float, Literal["on", "off"], int],
]
AutomationCurve = Union[Sequence[float], Callable[[float], float]]


def _resolve_param_id(param: str | ParamId) -> ParamId:
    if isinstance(param, ParamId):
        return param
    key = param.strip().lower()
    if key in PRESET_PARAM_MAP:
        return PRESET_PARAM_MAP[key]
    raise KeyError(f"Unknown parameter name: {param!r}")


def _sample_curve(
    curve: AutomationCurve,
    block_idx: int,
    num_blocks: int,
    block_start_frame: int,
    total_frames: int,
    sample_rate: float,
) -> float:
    if callable(curve):
        return float(curve(block_start_frame / sample_rate))

    n = len(curve)
    if n == 0:
        raise ValueError("Automation curve must not be empty")
    if n == 1:
        return float(curve[0])
    if n == num_blocks:
        return float(curve[block_idx])
    if n == total_frames:
        return float(curve[min(block_start_frame, n - 1)])

    # Linear interpolation across arbitrary-length curve
    pos = (block_start_frame / max(1, total_frames - 1)) * (n - 1)
    lo = min(n - 1, int(math.floor(pos)))
    hi = min(n - 1, lo + 1)
    frac = pos - lo
    return float(curve[lo]) * (1.0 - frac) + float(curve[hi]) * frac


class RenderEngine:
    """DawDreamer-inspired offline audio renderer with timed MIDI and block-wise automation."""

    def __init__(
        self,
        sample_rate: float = 48_000.0,
        block_size: int = 128,
        backend: Literal["rust", "cpp"] = "rust",
        lib_path: str | Path | None = None,
    ) -> None:
        if sample_rate <= 0:
            raise ValueError("sample_rate must be positive")
        if block_size <= 0:
            raise ValueError("block_size must be positive")
        self.sample_rate = float(sample_rate)
        self.block_size = int(block_size)
        self.backend = backend
        self.engine = PolySynthEngine(
            sample_rate=self.sample_rate,
            max_block_size=max(self.block_size, 512),
            backend=backend,
            lib_path=lib_path,
        )

    def reset(self) -> None:
        self.engine.reset()

    def set_param(self, param: str | ParamId, value: Any) -> None:
        param_id = _resolve_param_id(param)
        self.engine.set_param(param_id, _coerce_param_value(param_id, value))

    def load_preset(self, json_path: str | Path) -> dict[str, Any]:
        return self.engine.load_preset(json_path)

    def render(
        self,
        duration_sec: float,
        midi_events: Iterable[MidiEvent] = (),
        automation: Mapping[str | ParamId, AutomationCurve] | None = None,
    ) -> tuple[array.array, array.array]:
        """Render offline stereo float32 buffers with timed MIDI events and block-wise automation.

        Args:
            duration_sec: Total render length in seconds.
            midi_events: Iterable of `(time_sec, "on"|"off", note, velocity)` tuples.
            automation: Optional mapping of parameter name (e.g. `"cutoff_hz"`, `"drive"`,
                `"resonance_q"`) or `ParamId` to a float sequence or callable `(time_sec) -> float`.

        Returns:
            `(left, right)` stereo `array.array("f")` float32 buffers of length
            `int(round(duration_sec * sample_rate))`.
        """
        if duration_sec < 0:
            raise ValueError("duration_sec must be non-negative")
        total_frames = int(round(duration_sec * self.sample_rate))
        if total_frames == 0:
            return array.array("f"), array.array("f")

        # Normalize and sort MIDI events by sample timestamp (stable for equal timestamps).
        scheduled: list[tuple[int, str, int, float]] = []
        for ev in midi_events:
            if len(ev) == 4:
                t_sec, kind, note, velocity = ev
            elif len(ev) == 3:
                t_sec, kind, note = ev
                velocity = 0.8 if kind == "on" else 0.0
            else:
                raise ValueError(f"Invalid MIDI event tuple: {ev!r}")
            kind_norm = str(kind).strip().lower()
            if kind_norm not in ("on", "off"):
                raise ValueError(f"MIDI event kind must be 'on' or 'off', got {kind!r}")
            frame = max(0, int(round(float(t_sec) * self.sample_rate)))
            scheduled.append((frame, kind_norm, int(note), float(velocity)))
        scheduled.sort(key=lambda item: item[0])

        resolved_auto: list[tuple[ParamId, AutomationCurve]] = []
        if automation:
            for key, curve in automation.items():
                resolved_auto.append((_resolve_param_id(key), curve))

        num_blocks = (total_frames + self.block_size - 1) // self.block_size
        out_l = array.array("f")
        out_r = array.array("f")

        ev_idx = 0
        num_events = len(scheduled)

        for block_idx in range(num_blocks):
            block_start = block_idx * self.block_size
            block_end = min(total_frames, block_start + self.block_size)

            # Apply block-wise parameter automation at block start.
            for param_id, curve in resolved_auto:
                val = _sample_curve(
                    curve,
                    block_idx=block_idx,
                    num_blocks=num_blocks,
                    block_start_frame=block_start,
                    total_frames=total_frames,
                    sample_rate=self.sample_rate,
                )
                self.engine.set_param(param_id, val)

            cursor = block_start
            while cursor < block_end:
                # Dispatch any events scheduled at or before cursor.
                while ev_idx < num_events and scheduled[ev_idx][0] <= cursor:
                    _, kind, note, velocity = scheduled[ev_idx]
                    if kind == "on":
                        self.engine.note_on(note, velocity)
                    else:
                        self.engine.note_off(note)
                    ev_idx += 1

                next_ev_frame = scheduled[ev_idx][0] if ev_idx < num_events else block_end
                seg_end = min(block_end, next_ev_frame)
                seg_frames = seg_end - cursor
                if seg_frames > 0:
                    seg_l, seg_r = self.engine.process(seg_frames)
                    out_l.extend(seg_l)
                    out_r.extend(seg_r)
                    cursor = seg_end

        return out_l, out_r

    def close(self) -> None:
        self.engine.close()

    def __enter__(self) -> "RenderEngine":
        return self

    def __exit__(self, *args) -> None:
        self.close()
