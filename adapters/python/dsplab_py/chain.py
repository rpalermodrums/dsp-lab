from __future__ import annotations

import array
import math
from pathlib import Path
import struct
import sys
from typing import Iterator, Protocol, Sequence, runtime_checkable

from .engine import PolySynthEngine


def _as_float_array(buf: Sequence[float]) -> array.array:
    if isinstance(buf, array.array) and buf.typecode == "f":
        return buf
    return array.array("f", (float(x) for x in buf))


@runtime_checkable
class StereoStage(Protocol):
    """Protocol for stereo post-processing stages in a ProcessorChain."""

    def process(
        self, left: array.array, right: array.array
    ) -> tuple[array.array, array.array]: ...


class GainStage:
    """Applies a linear gain derived from decibels to a stereo signal."""

    def __init__(self, gain_db: float = 0.0) -> None:
        self._gain_db = float(gain_db)
        self._linear_gain = 10.0 ** (self._gain_db / 20.0)

    @property
    def gain_db(self) -> float:
        return self._gain_db

    @gain_db.setter
    def gain_db(self, value: float) -> None:
        self._gain_db = float(value)
        self._linear_gain = 10.0 ** (self._gain_db / 20.0)

    @property
    def linear_gain(self) -> float:
        return self._linear_gain

    def process(
        self, left: array.array, right: array.array
    ) -> tuple[array.array, array.array]:
        if len(left) != len(right):
            raise ValueError("Stereo buffer length mismatch")
        g = self._linear_gain
        out_l = array.array("f", (x * g for x in left))
        out_r = array.array("f", (x * g for x in right))
        return out_l, out_r


class SoftClipStage:
    """Smooth hyperbolic tangent soft-clipping saturator."""

    def __init__(self, drive: float = 1.0, output_gain: float = 1.0) -> None:
        if drive <= 0.0:
            raise ValueError(f"SoftClipStage drive must be > 0, got {drive}")
        self.drive = float(drive)
        self.output_gain = float(output_gain)

    def process(
        self, left: array.array, right: array.array
    ) -> tuple[array.array, array.array]:
        if len(left) != len(right):
            raise ValueError("Stereo buffer length mismatch")
        d = self.drive
        g = self.output_gain
        tanh = math.tanh
        out_l = array.array("f", (tanh(x * d) * g for x in left))
        out_r = array.array("f", (tanh(x * d) * g for x in right))
        return out_l, out_r


class MidSideWidthStage:
    """Mid/Side stereo width stage (0.0 = mono, 1.0 = unity, >1.0 = wider)."""

    def __init__(self, width: float = 1.0) -> None:
        if width < 0.0:
            raise ValueError(f"MidSideWidthStage width must be >= 0, got {width}")
        self.width = float(width)

    def process(
        self, left: array.array, right: array.array
    ) -> tuple[array.array, array.array]:
        if len(left) != len(right):
            raise ValueError("Stereo buffer length mismatch")
        w = self.width
        out_l = array.array("f")
        out_r = array.array("f")
        for l, r in zip(left, right):
            mid = 0.5 * (l + r)
            side = 0.5 * (l - r) * w
            out_l.append(mid + side)
            out_r.append(mid - side)
        return out_l, out_r


class ProcessorChain:
    """Spotify pedalboard-inspired composable audio pipeline.

    Chains a stereo source (`PolySynthEngine`) through an ordered list of
    stereo post-processing stages (`GainStage`, `SoftClipStage`, `MidSideWidthStage`,
    or any custom `StereoStage`).
    """

    def __init__(
        self,
        source: PolySynthEngine | None = None,
        stages: Sequence[StereoStage] | None = None,
    ) -> None:
        self.source = source
        self.stages: list[StereoStage] = list(stages) if stages else []

    def add(self, stage: StereoStage) -> "ProcessorChain":
        self.stages.append(stage)
        return self

    def process_buffers(
        self, left: Sequence[float], right: Sequence[float]
    ) -> tuple[array.array, array.array]:
        buf_l = _as_float_array(left)
        buf_r = _as_float_array(right)
        if len(buf_l) != len(buf_r):
            raise ValueError("Stereo buffer length mismatch")
        for stage in self.stages:
            buf_l, buf_r = stage.process(buf_l, buf_r)
        return buf_l, buf_r

    def process(self, num_frames: int) -> tuple[array.array, array.array]:
        if self.source is None:
            raise RuntimeError("ProcessorChain has no source; pass a PolySynthEngine or call process_buffers()")
        buf_l, buf_r = self.source.process(num_frames)
        return self.process_buffers(buf_l, buf_r)

    def render_to_wav(
        self,
        path: str | Path,
        num_frames: int,
        sample_rate: int | None = None,
        block_size: int = 512,
    ) -> int:
        """Stream-render `num_frames` through the chain directly to a 16-bit stereo WAV file."""
        if self.source is None:
            raise RuntimeError("ProcessorChain has no source to render")
        if num_frames < 0:
            raise ValueError("num_frames must be non-negative")
        if block_size <= 0:
            raise ValueError("block_size must be positive")
        sr = int(round(sample_rate if sample_rate is not None else self.source.sample_rate))
        remaining = int(num_frames)
        with StreamingWavWriter(path, sr) as writer:
            while remaining > 0:
                n = min(block_size, remaining)
                buf_l, buf_r = self.process(n)
                writer.write_block(buf_l, buf_r)
                remaining -= n
            return writer.frames_written

    def __len__(self) -> int:
        return len(self.stages)

    def __iter__(self) -> Iterator[StereoStage]:
        return iter(self.stages)

    def __enter__(self) -> "ProcessorChain":
        return self

    def __exit__(self, *args) -> None:
        return None


class StreamingWavWriter:
    """O(1)-memory chunked 16-bit PCM stereo WAV writer context manager.

    Usage:
        with StreamingWavWriter(path, 48000) as w:
            w.write_block(left, right)
    """

    _NUM_CHANNELS = 2
    _BITS_PER_SAMPLE = 16
    _BYTES_PER_SAMPLE = _BITS_PER_SAMPLE // 8
    _BLOCK_ALIGN = _NUM_CHANNELS * _BYTES_PER_SAMPLE

    def __init__(self, path: str | Path, sample_rate: int = 48_000) -> None:
        if sample_rate <= 0:
            raise ValueError(f"sample_rate must be positive, got {sample_rate}")
        self.path = Path(path)
        self.sample_rate = int(sample_rate)
        self.frames_written = 0
        self.data_bytes = 0
        self._closed = False
        self._file = self.path.open("wb")
        self._write_header(data_size=0)

    def _write_header(self, data_size: int) -> None:
        byte_rate = self.sample_rate * self._BLOCK_ALIGN
        riff_size = 36 + data_size
        header = struct.pack(
            "<4sI4s4sIHHIIHH4sI",
            b"RIFF",
            riff_size,
            b"WAVE",
            b"fmt ",
            16,  # PCM fmt chunk size
            1,   # AudioFormat = 1 (PCM)
            self._NUM_CHANNELS,
            self.sample_rate,
            byte_rate,
            self._BLOCK_ALIGN,
            self._BITS_PER_SAMPLE,
            b"data",
            data_size,
        )
        self._file.write(header)

    def write_block(self, left: Sequence[float], right: Sequence[float]) -> int:
        if self._closed:
            raise ValueError("Cannot write to a closed StreamingWavWriter")
        n = len(left)
        if n != len(right):
            raise ValueError(f"Stereo block length mismatch: {n} != {len(right)}")
        if n == 0:
            return 0

        pcm = array.array("h")
        for l, r in zip(left, right):
            cl = -1.0 if l < -1.0 else (1.0 if l > 1.0 else l)
            cr = -1.0 if r < -1.0 else (1.0 if r > 1.0 else r)
            pcm.append(int(round(cl * 32767.0)))
            pcm.append(int(round(cr * 32767.0)))

        if sys.byteorder != "little":
            pcm.byteswap()

        raw = pcm.tobytes()
        self._file.write(raw)
        self.frames_written += n
        self.data_bytes += len(raw)
        return n

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        try:
            self._file.seek(4)
            self._file.write(struct.pack("<I", 36 + self.data_bytes))
            self._file.seek(40)
            self._file.write(struct.pack("<I", self.data_bytes))
            self._file.flush()
        finally:
            self._file.close()

    def __enter__(self) -> "StreamingWavWriter":
        return self

    def __exit__(self, *args) -> None:
        self.close()
