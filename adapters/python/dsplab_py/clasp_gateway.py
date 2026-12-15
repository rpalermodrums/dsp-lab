from __future__ import annotations

import argparse
import copy
import hashlib
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import math
from pathlib import Path
import re
import tempfile
import threading
from typing import Any, Mapping, Sequence
from urllib.parse import unquote, urlsplit

from .pocket_adapters import (
    BackendName,
    PROFILE_CLASP_WORKBENCH,
    PROFILE_REFERENCE,
    _repo_root,
    _sha256_file,
    _validate_backend,
    capabilities_list,
)
from .reference_renderer import midi_reference_render_wav

SCHEMA_CLASP_ERROR = "dsplab.error/v1"
SCHEMA_CLASP_VOICINGS = "dsplab.clasp-voicings/v1"
SCHEMA_CLASP_SEAL_RENDER = "dsplab.clasp-seal-render/v1"
SCHEMA_CLASP_LISTENING_REPORT = "dsplab.clasp-listening-report/v1"

VOICING_PROFILE_IDS: tuple[str, ...] = (
    "no_addition",
    "shell_3_7_plus_bass",
    "rootless_type_a_b",
    "drop2_closed",
    "quartal_modal",
)

VALID_LISTENING_DECISIONS: tuple[str, ...] = (
    "keep",
    "revise",
    "reject",
    "no_addition",
)

_SAFE_ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$")
_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
_CHORD_ROOT_RE = re.compile(r"^([A-Ga-g])([#b♯♭]?)(.*)$")

_NOTE_TO_PC: dict[str, int] = {
    "C": 0,
    "B#": 0,
    "C#": 1,
    "DB": 1,
    "D": 2,
    "D#": 3,
    "EB": 3,
    "E": 4,
    "FB": 4,
    "E#": 5,
    "F": 5,
    "F#": 6,
    "GB": 6,
    "G": 7,
    "G#": 8,
    "AB": 8,
    "A": 9,
    "A#": 10,
    "BB": 10,
    "B": 11,
    "CB": 11,
}

_PC_NAMES: tuple[str, ...] = (
    "C",
    "Db",
    "D",
    "Eb",
    "E",
    "F",
    "Gb",
    "G",
    "Ab",
    "A",
    "Bb",
    "B",
)

_ALLOWED_LOOPBACK_HOSTS: frozenset[str] = frozenset(
    {"127.0.0.1", "localhost", "::1", "[::1]"}
)

_MIME_TYPES: dict[str, str] = {
    ".html": "text/html; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".mjs": "text/javascript; charset=utf-8",
    ".wasm": "application/wasm",
    ".css": "text/css; charset=utf-8",
    ".json": "application/json; charset=utf-8",
    ".wav": "audio/wav",
    ".svg": "image/svg+xml",
}


def _make_error(
    code: str,
    message: str,
    *,
    request_id: str | None = None,
    details: Mapping[str, Any] | None = None,
) -> dict[str, Any]:
    err: dict[str, Any] = {
        "schema": SCHEMA_CLASP_ERROR,
        "ok": False,
        "code": str(code),
        "message": str(message),
    }
    if request_id is not None:
        err["request_id"] = str(request_id)
    if details:
        err["details"] = dict(details)
    return err


def _validate_safe_id(raw_id: Any, field_name: str = "request_id") -> str | None:
    if not isinstance(raw_id, str):
        return None
    s = raw_id.strip()
    if not s or ".." in s or not _SAFE_ID_RE.match(s):
        return None
    return s


def _canonical_sha256(obj: Any) -> str:
    encoded = json.dumps(
        obj,
        sort_keys=True,
        separators=(",", ":"),
        ensure_ascii=True,
    ).encode("utf-8")
    return hashlib.sha256(encoded).hexdigest()


def _midi_to_note_name(midi_note: int) -> str:
    pc = int(midi_note) % 12
    octave = (int(midi_note) // 12) - 1
    return f"{_PC_NAMES[pc]}{octave}"


def _parse_chord_symbol(raw_symbol: str) -> dict[str, Any]:
    """Deterministically parse a chord symbol into pitch-class intervals (zero ML/network)."""
    sym = raw_symbol.strip()
    if not sym:
        raise ValueError("Empty chord symbol")

    # Handle optional slash bass (e.g. Dm9/G)
    slash_parts = sym.split("/", 1)
    main_sym = slash_parts[0].strip()
    m = _CHORD_ROOT_RE.match(main_sym)
    if not m:
        raise ValueError(f"Unrecognized chord root in symbol {raw_symbol!r}")

    letter = m.group(1).upper()
    acc_raw = m.group(2).replace("♯", "#").replace("♭", "b")
    acc = acc_raw.upper()
    qual = m.group(3).strip()

    root_key = f"{letter}{acc}"
    if root_key not in _NOTE_TO_PC:
        raise ValueError(f"Invalid chord root {root_key!r} in {raw_symbol!r}")
    root_pc = _NOTE_TO_PC[root_key]

    bass_pc = root_pc
    if len(slash_parts) == 2 and slash_parts[1].strip():
        bm = _CHORD_ROOT_RE.match(slash_parts[1].strip())
        if bm and bm.group(3).strip() == "":
            b_key = f"{bm.group(1).upper()}{bm.group(2).replace('♯', '#').replace('♭', 'b').upper()}"
            if b_key in _NOTE_TO_PC:
                bass_pc = _NOTE_TO_PC[b_key]

    ql = qual.lower()
    is_dim = "dim" in ql or "o" in ql
    is_half_dim = "m7b5" in ql or "min7b5" in ql or "ø" in ql
    is_aug = "aug" in ql or "+" in ql or "#5" in ql
    is_sus4 = "sus4" in ql or ("sus" in ql and "sus2" not in ql)
    is_sus2 = "sus2" in ql
    is_alt = "alt" in ql

    # Distinguish major-7 ("maj7", "maj9", "maj13", "M7", "Δ") from minor ("m7", "m9", "min", "-")
    has_maj7 = ("maj" in ql) or ("Δ" in qual) or qual.startswith("M7") or qual.startswith("M9")
    is_minor = False
    if not has_maj7 and not is_dim:
        if (
            ql.startswith("m")
            or ql.startswith("min")
            or ql.startswith("-")
            or is_half_dim
        ):
            is_minor = True

    # 3rd
    if is_sus2:
        third = 2
    elif is_sus4:
        third = 5
    elif is_minor or is_dim or is_half_dim:
        third = 3
    else:
        third = 4

    # 5th
    if is_dim or is_half_dim or "b5" in ql:
        fifth = 6
    elif is_aug or is_alt or "b13" in ql:
        fifth = 8
    else:
        fifth = 7

    # 7th
    if "dim7" in ql or "o7" in ql:
        seventh = 9
    elif has_maj7:
        seventh = 11
    elif (
        any(tok in ql for tok in ("7", "9", "11", "13", "alt"))
        and "add9" not in ql
        and "6/9" not in ql
    ):
        seventh = 10
    elif "6" in ql:
        seventh = 9
    else:
        # Default 7th color when voicing 4-part extensions for triads
        seventh = 10 if is_minor else 11

    # 9th
    if is_alt or "#9" in ql:
        ninth = 15
    elif "b9" in ql or is_half_dim:
        ninth = 13
    else:
        ninth = 14

    # Upper color (11th / 13th)
    if "13" in ql:
        color = 21 if "b13" not in ql and not is_alt else 20
    elif "#11" in ql:
        color = 18
    elif "11" in ql or is_minor:
        color = 17
    elif is_alt:
        color = 20  # b13
    else:
        color = 21  # natural 13

    return {
        "symbol": sym,
        "root_pc": root_pc,
        "bass_pc": bass_pc,
        "third": third,
        "fifth": fifth,
        "seventh": seventh,
        "ninth": ninth,
        "color": color,
        "is_minor": is_minor,
        "is_alt": is_alt,
    }


def _normalize_progression_input(progression: Any) -> list[dict[str, Any]]:
    """Parse progression list or arrow/comma-delimited string into timed chord specs."""
    raw_items: list[Any]
    if isinstance(progression, str):
        tokens = [
            tok.strip()
            for tok in re.split(r"\s*(?:->|→|\||,)\s*", progression.strip())
            if tok.strip()
        ]
        if len(tokens) == 1 and " " in tokens[0]:
            tokens = [t.strip() for t in tokens[0].split() if t.strip()]
        raw_items = tokens
    elif isinstance(progression, Sequence) and not isinstance(progression, (bytes, bytearray)):
        raw_items = list(progression)
    else:
        raise ValueError("progression must be a non-empty list of chord symbols or 'A -> B' string")

    if len(raw_items) == 0 or len(raw_items) > 32:
        raise ValueError("progression must contain between 1 and 32 chords")

    parsed_chords: list[dict[str, Any]] = []
    cursor_qn = 0.0
    for idx, item in enumerate(raw_items):
        if isinstance(item, str):
            info = _parse_chord_symbol(item)
            start_qn = cursor_qn
            dur_qn = 2.0
        elif isinstance(item, Mapping):
            raw_sym = item.get("symbol", item.get("chord"))
            if not isinstance(raw_sym, str) or not raw_sym.strip():
                raise ValueError(f"Chord entry {idx} missing 'symbol' string")
            info = _parse_chord_symbol(raw_sym)
            start_qn = float(item.get("start_qn", cursor_qn))
            dur_qn = float(item.get("duration_qn", 2.0))
        else:
            raise ValueError(f"Unsupported chord entry at index {idx}: {item!r}")

        if not math.isfinite(start_qn) or start_qn < 0.0:
            raise ValueError(f"Invalid start_qn at chord {idx}: {start_qn!r}")
        if not math.isfinite(dur_qn) or dur_qn <= 0.0:
            raise ValueError(f"Invalid duration_qn at chord {idx}: {dur_qn!r}")

        info["index"] = idx
        info["start_qn"] = round(start_qn, 6)
        info["duration_qn"] = round(dur_qn, 6)
        parsed_chords.append(info)
        cursor_qn = start_qn + dur_qn

    return parsed_chords


def _choose_smooth_voicing(
    candidate_sets: list[list[int]],
    prev_voices: list[int] | None,
    center_midi: float = 60.0,
) -> list[int]:
    """Select the sorted MIDI pitch tuple minimizing L1 semitone distance to `prev_voices`."""
    normalized = [sorted(int(p) for p in cand) for cand in candidate_sets]
    if prev_voices is None:
        return min(
            normalized,
            key=lambda v: (
                abs((sum(v) / len(v)) - center_midi),
                v[-1] - v[0],
                v[0],
            ),
        )
    prev_sorted = sorted(prev_voices)
    return min(
        normalized,
        key=lambda v: (
            sum(abs(a - b) for a, b in zip(prev_sorted, v)),
            -len(set(prev_sorted) & set(v)),
            abs((sum(v) / len(v)) - center_midi),
            v[0],
        ),
    )


def _generate_profile_voicings(
    profile_id: str,
    chords: Sequence[Mapping[str, Any]],
) -> list[list[int]]:
    """Deterministically voice `chords` under a single bounded geometric voicing profile."""
    result: list[list[int]] = []
    prev: list[int] | None = None

    for ch in chords:
        root_pc = int(ch["root_pc"])
        bass_pc = int(ch["bass_pc"])
        third = int(ch["third"])
        fifth = int(ch["fifth"])
        seventh = int(ch["seventh"])
        ninth = int(ch["ninth"])
        color = int(ch["color"])

        if profile_id == "no_addition":
            # Deterministic baseline: unadorned root-position triad in octave 3/4 (zero voice-leading)
            base_root = 48 + root_pc
            chosen = sorted([base_root, base_root + third, base_root + fifth])

        elif profile_id == "shell_3_7_plus_bass":
            # Bass root in [36..47] + smooth 3rd/7th guide-tone pair in [52..69]
            bass_note = 36 + bass_pc
            pc3 = (root_pc + third) % 12
            pc7 = (root_pc + seventh) % 12
            guide_options: list[list[int]] = []
            for oct3 in (48, 60):
                for oct7 in (48, 60):
                    n3 = oct3 + pc3
                    n7 = oct7 + pc7
                    if n3 != n7 and 50 <= min(n3, n7) and max(n3, n7) <= 71 and abs(n3 - n7) <= 11:
                        guide_options.append(sorted([n3, n7]))
            if not guide_options:
                guide_options.append(sorted([48 + pc3, 48 + pc7 + (12 if pc7 <= pc3 else 0)]))
            prev_guides = prev[1:] if (prev is not None and len(prev) == 3) else None
            chosen_guides = _choose_smooth_voicing(guide_options, prev_guides, center_midi=60.0)
            chosen = [bass_note, chosen_guides[0], chosen_guides[1]]

        elif profile_id == "rootless_type_a_b":
            # Bill Evans Type A (3-5-7-9) and Type B (7-9-3-13/5) 4-way rootless shapes in [50..74]
            pc3 = (root_pc + third) % 12
            pc5 = (root_pc + fifth) % 12
            pc7 = (root_pc + seventh) % 12
            pc9 = (root_pc + ninth) % 12
            pc13 = (root_pc + color) % 12

            options: list[list[int]] = []
            # Type A: 3 - 5/13 - 7 - 9 stacked ascending
            for base3 in (48 + pc3, 60 + pc3):
                n3 = base3
                p2_pc = pc13 if (color % 12) not in (pc3, pc7, pc9) and int(ch["seventh"]) == 10 else pc5
                n5 = n3 + ((p2_pc - pc3) % 12 or 12)
                n7 = n5 + ((pc7 - p2_pc) % 12 or 12)
                n9 = n7 + ((pc9 - pc7) % 12 or 12)
                cand = [n3, n5, n7, n9]
                if 48 <= cand[0] and cand[-1] <= 76:
                    options.append(cand)

            # Type B: 7 - 9 - 3 - 13/5 stacked ascending
            for base7 in (48 + pc7, 60 + pc7):
                n7 = base7
                n9 = n7 + ((pc9 - pc7) % 12 or 12)
                n3 = n9 + ((pc3 - pc9) % 12 or 12)
                top_pc = pc13 if (pc13 not in (pc7, pc9, pc3)) else pc5
                n_top = n3 + ((top_pc - pc3) % 12 or 12)
                cand = [n7, n9, n3, n_top]
                if 48 <= cand[0] and cand[-1] <= 76:
                    options.append(cand)

            if not options:
                base3 = 48 + pc3
                options.append(sorted([base3, base3 + 4, base3 + 7, base3 + 11]))
            chosen = _choose_smooth_voicing(options, prev, center_midi=60.5)

        elif profile_id == "drop2_closed":
            # 4-way seventh chord inversions with second-from-top voice dropped an octave
            pcs = [
                root_pc,
                (root_pc + third) % 12,
                (root_pc + fifth) % 12,
                (root_pc + seventh) % 12,
            ]
            # Ensure 4 distinct pitch classes
            dedup: list[int] = []
            for p in pcs:
                if p not in dedup:
                    dedup.append(p)
            if len(dedup) < 4:
                extra = (root_pc + ninth) % 12
                if extra not in dedup:
                    dedup.append(extra)
            while len(dedup) < 4:
                for step in (2, 4, 7, 9, 11):
                    cand_pc = (root_pc + step) % 12
                    if cand_pc not in dedup:
                        dedup.append(cand_pc)
                        break

            drop2_options: list[list[int]] = []
            for rot in range(4):
                ordered_pcs = dedup[rot:] + dedup[:rot]
                for base_oct in (48, 60):
                    closed = [base_oct + ordered_pcs[0]]
                    for nxt_pc in ordered_pcs[1:]:
                        delta = (nxt_pc - (closed[-1] % 12)) % 12
                        closed.append(closed[-1] + (delta if delta > 0 else 12))
                    # Drop the 2nd highest voice (index 2) down 12 semitones
                    d2 = sorted([closed[0], closed[1], closed[2] - 12, closed[3]])
                    if 45 <= d2[0] and d2[-1] <= 76:
                        drop2_options.append(d2)

            chosen = _choose_smooth_voicing(drop2_options, prev, center_midi=59.5)

        elif profile_id == "quartal_modal":
            # 4-voice So-What / McCoy Tyner quartal stacks (+5, +5, +4 or +5, +5, +5) anchored on chord tones
            anchor_pcs = [
                root_pc,
                (root_pc + third) % 12,
                (root_pc + seventh) % 12,
                (root_pc + ninth) % 12,
            ]
            quartal_options: list[list[int]] = []
            for apc in anchor_pcs:
                for base_oct in (48, 60):
                    b0 = base_oct + apc
                    top_int = 4 if bool(ch["is_minor"]) else 5
                    stack = [b0, b0 + 5, b0 + 10, b0 + 10 + top_int]
                    if 48 <= stack[0] and stack[-1] <= 77:
                        quartal_options.append(stack)
            chosen = _choose_smooth_voicing(quartal_options, prev, center_midi=61.5)

        else:
            raise ValueError(f"Unknown voicing profile {profile_id!r}")

        result.append(chosen)
        prev = chosen

    return result


def _compute_voice_leading_metrics(chord_voicings: Sequence[Sequence[int]]) -> dict[str, int]:
    """Compute purely geometric voice-leading numbers with zero preference judgments."""
    if not chord_voicings:
        return {
            "total_semitone_motion": 0,
            "common_tones": 0,
            "register_span_semis": 0,
            "voice_count": 0,
            "chord_transitions": 0,
        }

    total_motion = 0
    common_tones = 0
    all_pitches: list[int] = []

    for idx, v in enumerate(chord_voicings):
        sv = sorted(int(p) for p in v)
        all_pitches.extend(sv)
        if idx > 0:
            prev_sv = sorted(int(p) for p in chord_voicings[idx - 1])
            common_tones += len(set(prev_sv) & set(sv))
            if len(prev_sv) == len(sv):
                total_motion += sum(abs(a - b) for a, b in zip(prev_sv, sv))
            else:
                for p in sv:
                    total_motion += min(abs(p - q) for q in prev_sv)

    span = (max(all_pitches) - min(all_pitches)) if all_pitches else 0
    return {
        "total_semitone_motion": int(total_motion),
        "common_tones": int(common_tones),
        "register_span_semis": int(span),
        "voice_count": len(chord_voicings[0]),
        "chord_transitions": max(0, len(chord_voicings) - 1),
    }


_PROFILE_METADATA: dict[str, dict[str, Any]] = {
    "no_addition": {
        "label": "Baseline (No Addition)",
        "is_baseline": True,
        "geometry": "Unadorned root-position triads with zero added extensions or voice-leading.",
    },
    "shell_3_7_plus_bass": {
        "label": "Shell 3-7 + Bass",
        "is_baseline": False,
        "geometry": "Bass root anchor plus minimal-motion 3rd/7th guide-tone dyad.",
    },
    "rootless_type_a_b": {
        "label": "Rootless Type A/B",
        "is_baseline": False,
        "geometry": "Four-voice 3-5-7-9 / 7-9-3-13 rootless guide-tone & upper-structure voicings.",
    },
    "drop2_closed": {
        "label": "Drop-2 Four-Way",
        "is_baseline": False,
        "geometry": "Four-way seventh inversions with second-from-top voice dropped one octave.",
    },
    "quartal_modal": {
        "label": "Quartal Modal Stack",
        "is_baseline": False,
        "geometry": "Four-voice stacked fourths/major-third modal voicings across chord anchors.",
    },
}


class ClaspGateway:
    """Pocket Layer-3 Clasp-compatible local gateway engine (`dsplab_clasp_workbench/v1`).

    Enforces:
    - Idempotent `request_id` journaling under `work_dir/requests/<request_id>.json`:
      identical `(endpoint, request_id, canonical_payload_sha256)` replays stored receipt with
      `"replayed": True`, whereas reusing `request_id` with a different payload/endpoint returns
      structured `{"schema": "dsplab.error/v1", "code": "idempotency_conflict", ...}`.
    - Bounded deterministic voicing candidate generation (`no_addition` + 4 profiles) with
      transparent geometric metrics and zero musical preference claims.
    - Non-overwriting `dsplab_reference/v1` offline WAV render sealing (`work_dir/renders/<request_id>.wav`)
      with verified `output_sha256` and AURAL `measurement` sidecar.
    - Mandatory render-seal & attributed human-listening boundary before persisting any
      immutable `dsplab.clasp-listening-report/v1` record under `work_dir/reports/<report_sha256>.json`.
    """

    def __init__(self, work_dir: str | Path) -> None:
        self.work_dir = Path(work_dir).resolve()
        self.requests_dir = self.work_dir / "requests"
        self.renders_dir = self.work_dir / "renders"
        self.sealed_meta_dir = self.work_dir / "sealed_renders"
        self.reports_dir = self.work_dir / "reports"

        for d in (self.requests_dir, self.renders_dir, self.sealed_meta_dir, self.reports_dir):
            d.mkdir(parents=True, exist_ok=True)

        self._lock = threading.RLock()
        self._sealed_renders: dict[str, dict[str, Any]] = {}
        self._load_existing_sealed_renders()

    def _load_existing_sealed_renders(self) -> None:
        for meta_file in sorted(self.sealed_meta_dir.glob("*.json")):
            try:
                data = json.loads(meta_file.read_text(encoding="utf-8"))
                sha = data.get("output_sha256")
                if isinstance(sha, str) and _HEX64_RE.match(sha):
                    self._sealed_renders[sha] = data
            except (OSError, ValueError):
                continue

    def _check_idempotency(
        self,
        endpoint: str,
        request_id: str,
        payload_sha256: str,
    ) -> tuple[str, dict[str, Any] | None]:
        """Return `("fresh", None)`, `("replay", receipt)`, or `("conflict", error_dict)`."""
        journal_path = self.requests_dir / f"{request_id}.json"
        if not journal_path.is_file():
            return "fresh", None

        stored = json.loads(journal_path.read_text(encoding="utf-8"))
        if (
            stored.get("endpoint") == endpoint
            and stored.get("canonical_payload_sha256") == payload_sha256
        ):
            receipt = copy.deepcopy(stored["receipt"])
            receipt["replayed"] = True
            return "replay", receipt

        return "conflict", _make_error(
            "idempotency_conflict",
            (
                f"request_id {request_id!r} was already committed for endpoint "
                f"{stored.get('endpoint')!r} with a different canonical payload hash."
            ),
            request_id=request_id,
            details={
                "endpoint": endpoint,
                "existing_endpoint": stored.get("endpoint"),
                "payload_sha256": payload_sha256,
                "existing_payload_sha256": stored.get("canonical_payload_sha256"),
            },
        )

    def _commit_idempotent_receipt(
        self,
        endpoint: str,
        request_id: str,
        payload_sha256: str,
        receipt: dict[str, Any],
    ) -> dict[str, Any]:
        journal_path = self.requests_dir / f"{request_id}.json"
        stored_obj = {
            "request_id": request_id,
            "endpoint": endpoint,
            "canonical_payload_sha256": payload_sha256,
            "receipt": receipt,
        }
        blob = (json.dumps(stored_obj, indent=2, sort_keys=True) + "\n").encode("utf-8")
        with journal_path.open("xb") as fp:
            fp.write(blob)
        return copy.deepcopy(receipt)

    def get_capabilities(self) -> dict[str, Any]:
        """Return declarative `dsplab.capabilities/v1` payload (`GET /api/clasp/capabilities`)."""
        return capabilities_list()

    def propose_voicings(
        self,
        request_id: str,
        progression: Sequence[str | Mapping[str, Any]] | str,
        backend: BackendName = "rust",
    ) -> dict[str, Any]:
        """Deterministically propose `no_addition` baseline + 4 bounded voicing candidates."""
        req_id = _validate_safe_id(request_id)
        if req_id is None:
            return _make_error(
                "invalid_request_id",
                f"Invalid request_id {request_id!r}; expected safe alphanumeric/._- token.",
            )

        try:
            b = _validate_backend(backend)
        except ValueError as exc:
            return _make_error("invalid_backend", str(exc), request_id=req_id)

        try:
            chords = _normalize_progression_input(progression)
        except ValueError as exc:
            return _make_error("invalid_progression", str(exc), request_id=req_id)

        canonical_chords = [
            {
                "symbol": c["symbol"],
                "start_qn": c["start_qn"],
                "duration_qn": c["duration_qn"],
            }
            for c in chords
        ]
        payload_sha = _canonical_sha256(
            {
                "backend": b,
                "progression": canonical_chords,
            }
        )

        with self._lock:
            state, cached_or_err = self._check_idempotency(
                "propose_voicings", req_id, payload_sha
            )
            if cached_or_err is not None:
                return cached_or_err

            total_beats = max(c["start_qn"] + c["duration_qn"] for c in chords)
            candidates_list: list[dict[str, Any]] = []
            candidates_by_id: dict[str, dict[str, Any]] = {}

            for profile_id in VOICING_PROFILE_IDS:
                voicings = _generate_profile_voicings(profile_id, chords)
                metrics = _compute_voice_leading_metrics(voicings)
                meta = _PROFILE_METADATA[profile_id]

                chord_entries: list[dict[str, Any]] = []
                flat_notes: list[dict[str, Any]] = []
                for ch_spec, pitches in zip(chords, voicings):
                    s_qn = float(ch_spec["start_qn"])
                    d_qn = float(ch_spec["duration_qn"])
                    # Hold slightly inside chord boundary (96% gate) for crisp articulation
                    gate_qn = round(max(0.125, d_qn * 0.96), 6)
                    chord_entries.append(
                        {
                            "index": int(ch_spec["index"]),
                            "symbol": str(ch_spec["symbol"]),
                            "start_qn": s_qn,
                            "duration_qn": d_qn,
                            "midi_notes": list(pitches),
                            "note_names": [_midi_to_note_name(p) for p in pitches],
                        }
                    )
                    for voice_idx, pitch in enumerate(pitches):
                        flat_notes.append(
                            {
                                "note": int(pitch),
                                "start_qn": s_qn,
                                "duration_qn": gate_qn,
                                "velocity": 0.76 if voice_idx > 0 else 0.80,
                                "channel": (voice_idx % 15) + 1,
                            }
                        )

                cand_obj = {
                    "candidate_id": profile_id,
                    "label": meta["label"],
                    "is_baseline": meta["is_baseline"],
                    "geometry": meta["geometry"],
                    "metrics": metrics,
                    "chords": chord_entries,
                    "notes": flat_notes,
                }
                candidates_list.append(cand_obj)
                candidates_by_id[profile_id] = cand_obj

            receipt: dict[str, Any] = {
                "schema": SCHEMA_CLASP_VOICINGS,
                "profile": PROFILE_CLASP_WORKBENCH,
                "ok": True,
                "request_id": req_id,
                "backend": b,
                "evidence_kind": "hypothesis",
                "ranked": False,
                "preference_claim": "none",
                "human_listening": "not_performed",
                "progression": canonical_chords,
                "body_beats": round(float(total_beats), 6),
                "candidate_ids": list(VOICING_PROFILE_IDS),
                "candidates": candidates_list,
                "candidates_by_id": candidates_by_id,
                "replayed": False,
            }
            return self._commit_idempotent_receipt(
                "propose_voicings", req_id, payload_sha, receipt
            )

    def seal_render(
        self,
        request_id: str,
        candidate_id: str,
        notes: Sequence[Any],
        body_beats: float = 8.0,
        tail_sec: float = 1.0,
        backend: BackendName = "rust",
        *,
        sample_rate: int = 48_000,
        tempo_bpm: float = 120.0,
        preset_path: str | Path | None = None,
        pad_zones: Sequence[Mapping[str, Any]] | None = None,
        pad_triggers: Sequence[Any] | None = None,
    ) -> dict[str, Any]:
        """Render a deterministic non-overwriting `dsplab_reference/v1` WAV and seal its SHA-256."""
        req_id = _validate_safe_id(request_id)
        if req_id is None:
            return _make_error(
                "invalid_request_id",
                f"Invalid request_id {request_id!r}; expected safe alphanumeric/._- token.",
            )

        cand_id = _validate_safe_id(candidate_id, "candidate_id")
        if cand_id is None:
            return _make_error(
                "invalid_candidate_id",
                f"Invalid candidate_id {candidate_id!r}; expected non-empty identifier.",
                request_id=req_id,
            )

        try:
            b = _validate_backend(backend)
        except ValueError as exc:
            return _make_error("invalid_backend", str(exc), request_id=req_id)

        if not isinstance(notes, Sequence) or isinstance(notes, (str, bytes, bytearray)):
            return _make_error(
                "invalid_notes",
                "notes must be a sequence of note/event descriptors.",
                request_id=req_id,
            )

        notes_list = list(notes)
        pad_zones_list = list(pad_zones) if pad_zones is not None else None
        pad_triggers_list = list(pad_triggers) if pad_triggers is not None else None

        default_epiano = _repo_root() / "presets" / "voicing_epiano.json"
        resolved_preset: Path | None
        if preset_path is not None:
            resolved_preset = Path(preset_path)
        elif default_epiano.is_file():
            resolved_preset = default_epiano
        else:
            resolved_preset = None

        payload_sha = _canonical_sha256(
            {
                "candidate_id": cand_id,
                "notes": notes_list,
                "body_beats": float(body_beats),
                "tail_sec": float(tail_sec),
                "backend": b,
                "sample_rate": int(sample_rate),
                "tempo_bpm": float(tempo_bpm),
                "preset_name": resolved_preset.name if resolved_preset is not None else None,
                "pad_zones": pad_zones_list,
                "pad_triggers": pad_triggers_list,
            }
        )

        with self._lock:
            _, cached_or_err = self._check_idempotency("seal_render", req_id, payload_sha)
            if cached_or_err is not None:
                return cached_or_err

            wav_path = self.renders_dir / f"{req_id}.wav"
            if wav_path.exists():
                return _make_error(
                    "render_exists",
                    f"Refusing to overwrite existing render WAV: {wav_path.name}",
                    request_id=req_id,
                )

            try:
                render_rec = midi_reference_render_wav(
                    wav_path,
                    notes_list,
                    tempo_map=[(0, float(tempo_bpm))],
                    body_beats=float(body_beats),
                    tail_sec=float(tail_sec),
                    sample_rate=int(sample_rate),
                    preset_path=resolved_preset,
                    pad_zones=pad_zones_list,
                    pad_triggers=pad_triggers_list,
                    backend=b,
                )
            except (ValueError, TypeError, FileExistsError, RuntimeError) as exc:
                return _make_error("render_failed", str(exc), request_id=req_id)

            verified_sha = _sha256_file(wav_path)
            if verified_sha != render_rec["output_sha256"]:
                return _make_error(
                    "seal_hash_mismatch",
                    "On-disk WAV SHA-256 did not match render receipt.",
                    request_id=req_id,
                )

            sealed_record: dict[str, Any] = {
                "schema": SCHEMA_CLASP_SEAL_RENDER,
                "reference_schema": render_rec["schema"],
                "profile": PROFILE_REFERENCE,
                "ok": True,
                "request_id": req_id,
                "candidate_id": cand_id,
                "backend": b,
                "output_path": str(wav_path),
                "output_sha256": verified_sha,
                "render_url": f"/renders/{wav_path.name}",
                "sample_rate": int(render_rec["sample_rate"]),
                "channels": int(render_rec["channels"]),
                "tempo_bpm": float(tempo_bpm),
                "body_beats": float(render_rec["body_beats"]),
                "tail_sec": float(render_rec["tail_sec"]),
                "body_frames": int(render_rec["body_frames"]),
                "tail_frames": int(render_rec["tail_frames"]),
                "total_frames": int(render_rec["total_frames"]),
                "scheduled_event_count": int(render_rec["scheduled_event_count"]),
                "pad_zone_count": int(render_rec["pad_zone_count"]),
                "pad_trigger_count": int(render_rec["pad_trigger_count"]),
                "zero_implicit_mutation": True,
                "measurement": render_rec["measurement"],
                "human_listening": "not_performed",
                "replayed": False,
            }

            meta_path = self.sealed_meta_dir / f"{verified_sha}.json"
            if not meta_path.exists():
                meta_bytes = (json.dumps(sealed_record, indent=2, sort_keys=True) + "\n").encode(
                    "utf-8"
                )
                with meta_path.open("xb") as fp:
                    fp.write(meta_bytes)
            self._sealed_renders[verified_sha] = copy.deepcopy(sealed_record)

            return self._commit_idempotent_receipt(
                "seal_render", req_id, payload_sha, sealed_record
            )

    def _lookup_verified_sealed_render(self, render_sha256: Any) -> dict[str, Any] | None:
        if not isinstance(render_sha256, str):
            return None
        sha = render_sha256.strip().lower()
        if not _HEX64_RE.match(sha):
            return None

        entry = self._sealed_renders.get(sha)
        if entry is None:
            meta_path = self.sealed_meta_dir / f"{sha}.json"
            if meta_path.is_file():
                try:
                    entry = json.loads(meta_path.read_text(encoding="utf-8"))
                    self._sealed_renders[sha] = entry
                except (OSError, ValueError):
                    return None
        if entry is None:
            return None

        wav_path = Path(entry["output_path"]).resolve()
        if not wav_path.is_file() or not wav_path.is_relative_to(self.renders_dir):
            return None
        if _sha256_file(wav_path) != sha:
            return None
        return entry

    def submit_listening_report(
        self,
        request_id: str,
        render_sha256: str,
        actor: str,
        actor_kind: str,
        confirmed_listened: bool,
        start_frame: int,
        end_frame: int,
        decision: str,
        note: str = "",
    ) -> dict[str, Any]:
        """Validate render seal + human listening attribution and persist immutable listening report."""
        req_id = _validate_safe_id(request_id)
        if req_id is None:
            return _make_error(
                "invalid_request_id",
                f"Invalid request_id {request_id!r}; expected safe alphanumeric/._- token.",
            )

        payload_sha = _canonical_sha256(
            {
                "render_sha256": render_sha256,
                "actor": actor,
                "actor_kind": actor_kind,
                "confirmed_listened": confirmed_listened,
                "start_frame": start_frame,
                "end_frame": end_frame,
                "decision": decision,
                "note": note,
            }
        )

        with self._lock:
            _, cached_or_err = self._check_idempotency(
                "submit_listening_report", req_id, payload_sha
            )
            if cached_or_err is not None:
                return cached_or_err

            # 1. Mandatory offline render seal check
            sealed = self._lookup_verified_sealed_render(render_sha256)
            if sealed is None:
                return _make_error(
                    "unsealed_render",
                    (
                        "Refusing listening report: render_sha256 does not reference a verified "
                        "sealed dsplab_reference/v1 WAV in this workspace (live WASM previews are "
                        "not listening evidence)."
                    ),
                    request_id=req_id,
                )

            # 2. Human attribution check (agents/models may NEVER author listener verdicts)
            if actor_kind != "human" or not isinstance(actor, str) or not actor.strip():
                return _make_error(
                    "invalid_attribution",
                    (
                        "Refusing listening report: actor_kind must be 'human' and actor must be "
                        "a non-empty listener identifier."
                    ),
                    request_id=req_id,
                )

            # 3. Explicit listening confirmation check
            if confirmed_listened is not True:
                return _make_error(
                    "unconfirmed_listening",
                    (
                        "Refusing listening report: confirmed_listened must be explicitly True "
                        "for the declared [start_frame, end_frame) interval."
                    ),
                    request_id=req_id,
                )

            # 4. Half-open [start_frame, end_frame) interval bounds check
            total_frames = int(sealed["total_frames"])
            if (
                isinstance(start_frame, bool)
                or isinstance(end_frame, bool)
                or not isinstance(start_frame, int)
                or not isinstance(end_frame, int)
                or not (0 <= start_frame < end_frame <= total_frames)
            ):
                return _make_error(
                    "invalid_frame_interval",
                    (
                        f"Refusing listening report: [start_frame={start_frame!r}, "
                        f"end_frame={end_frame!r}) must satisfy 0 <= start_frame < end_frame <= "
                        f"{total_frames}."
                    ),
                    request_id=req_id,
                    details={"total_frames": total_frames},
                )

            # 5. Decision vocabulary check
            if not isinstance(decision, str) or decision not in VALID_LISTENING_DECISIONS:
                return _make_error(
                    "invalid_decision",
                    f"decision must be one of {VALID_LISTENING_DECISIONS}, got {decision!r}.",
                    request_id=req_id,
                )

            note_text = str(note).strip() if note is not None else ""
            normalized_sha = render_sha256.strip().lower()

            report_record: dict[str, Any] = {
                "schema": SCHEMA_CLASP_LISTENING_REPORT,
                "evidence_kind": "listener",
                "profile": PROFILE_REFERENCE,
                "request_id": req_id,
                "render_sha256": normalized_sha,
                "candidate_id": sealed["candidate_id"],
                "actor": actor.strip(),
                "actor_kind": "human",
                "confirmed_listened": True,
                "start_frame": int(start_frame),
                "end_frame": int(end_frame),
                "total_frames": total_frames,
                "sample_rate": int(sealed["sample_rate"]),
                "coverage": {
                    "start_frame": int(start_frame),
                    "end_frame": int(end_frame),
                    "total_frames": total_frames,
                    "sample_rate_hz": int(sealed["sample_rate"]),
                },
                "decision": decision,
                "note": note_text,
            }

            report_bytes = (json.dumps(report_record, indent=2, sort_keys=True) + "\n").encode(
                "utf-8"
            )
            report_sha256 = hashlib.sha256(report_bytes).hexdigest()
            report_path = self.reports_dir / f"{report_sha256}.json"

            if not report_path.exists():
                with report_path.open("xb") as fp:
                    fp.write(report_bytes)

            readback_bytes = report_path.read_bytes()
            if hashlib.sha256(readback_bytes).hexdigest() != report_sha256:
                return _make_error(
                    "report_integrity_failure",
                    "Read-back SHA-256 verification failed for persisted listening report.",
                    request_id=req_id,
                )

            receipt: dict[str, Any] = {
                **report_record,
                "ok": True,
                "report_sha256": report_sha256,
                "report_path": str(report_path),
                "replayed": False,
            }
            return self._commit_idempotent_receipt(
                "submit_listening_report", req_id, payload_sha, receipt
            )


def _error_code_to_http_status(code: str) -> int:
    if code in ("forbidden_origin", "forbidden_host", "forbidden_cross_site"):
        return int(HTTPStatus.FORBIDDEN)
    if code in ("idempotency_conflict", "render_exists"):
        return int(HTTPStatus.CONFLICT)
    if code in (
        "unsealed_render",
        "invalid_attribution",
        "unconfirmed_listening",
        "invalid_frame_interval",
        "invalid_decision",
    ):
        return int(HTTPStatus.UNPROCESSABLE_ENTITY)
    if code == "not_found":
        return int(HTTPStatus.NOT_FOUND)
    return int(HTTPStatus.BAD_REQUEST)


def _is_allowed_loopback_host_header(raw_host: str | None) -> bool:
    if not raw_host:
        return True
    h = raw_host.strip().lower()
    if h.startswith("["):
        end_bracket = h.find("]")
        if end_bracket == -1:
            return False
        host_only = h[: end_bracket + 1]
    else:
        host_only = h.split(":", 1)[0]
    return host_only in _ALLOWED_LOOPBACK_HOSTS


def _is_allowed_loopback_origin_header(raw_origin: str | None) -> bool:
    if raw_origin is None:
        return True
    origin = raw_origin.strip()
    if not origin or origin.lower() == "null":
        return False
    parsed = urlsplit(origin)
    if parsed.scheme not in ("http", "https"):
        return False
    hostname = (parsed.hostname or "").lower()
    return hostname in ("127.0.0.1", "localhost", "::1")


class ClaspWorkbenchServer:
    """Context-managed loopback-only (`127.0.0.1`) Clasp HTTP micro-app server."""

    def __init__(
        self,
        gateway: ClaspGateway,
        httpd: ThreadingHTTPServer,
        *,
        start_thread: bool = True,
    ) -> None:
        self.gateway = gateway
        self.httpd = httpd
        addr = httpd.server_address
        self.host = str(addr[0])
        self.port = int(addr[1])
        self.base_url = f"http://{self.host}:{self.port}"
        self._closed = False
        self._thread: threading.Thread | None = None
        if start_thread:
            self._thread = threading.Thread(
                target=self.httpd.serve_forever,
                kwargs={"poll_interval": 0.05},
                name=f"clasp-workbench-{self.port}",
                daemon=True,
            )
            self._thread.start()

    def serve_forever(self) -> None:
        if self._thread is not None:
            self._thread.join()
        else:
            self.httpd.serve_forever()

    def shutdown(self) -> None:
        self.close()

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        if self._thread is not None:
            self.httpd.shutdown()
            self._thread.join(timeout=3.0)
        self.httpd.server_close()

    def __enter__(self) -> "ClaspWorkbenchServer":
        return self

    def __exit__(self, *args: Any) -> None:
        self.close()


def start_clasp_workbench(
    work_dir: str | Path,
    port: int = 0,
    *,
    start_thread: bool = True,
    quiet: bool = True,
) -> ClaspWorkbenchServer:
    """Start the loopback-only (`127.0.0.1`) Clasp gateway & WASM audition micro-app server."""
    if isinstance(port, bool) or not isinstance(port, int) or not (0 <= port <= 65535):
        raise ValueError(f"port must be an integer in [0, 65535], got {port!r}")

    gateway = ClaspGateway(work_dir)
    repo_root = _repo_root()
    clasp_bench_root = (repo_root / "adapters" / "typescript" / "clasp-bench").resolve()
    web_demo_root = (repo_root / "adapters" / "typescript" / "web-demo").resolve()

    class _ClaspRequestHandler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt: str, *args: Any) -> None:
            if not quiet:
                super().log_message(fmt, *args)

        def _send_security_headers(self) -> None:
            # Cross-origin isolation required for SharedArrayBuffer + AudioWorklet scopes
            self.send_header("Cross-Origin-Opener-Policy", "same-origin")
            self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
            self.send_header("Cross-Origin-Resource-Policy", "same-origin")
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")

        def _send_bytes(
            self,
            status: int,
            body: bytes,
            content_type: str,
            *,
            head_only: bool = False,
        ) -> None:
            self.send_response(int(status))
            self._send_security_headers()
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            if not head_only:
                self.wfile.write(body)

        def _send_json(
            self,
            payload: Mapping[str, Any],
            *,
            status: int | None = None,
            head_only: bool = False,
        ) -> None:
            if status is None:
                if payload.get("schema") == SCHEMA_CLASP_ERROR:
                    status = _error_code_to_http_status(str(payload.get("code", "")))
                else:
                    status = int(HTTPStatus.OK)
            raw = (json.dumps(payload, sort_keys=True) + "\n").encode("utf-8")
            self._send_bytes(status, raw, "application/json; charset=utf-8", head_only=head_only)

        def _enforce_loopback_headers(self) -> bool:
            host_hdr = self.headers.get("Host")
            if not _is_allowed_loopback_host_header(host_hdr):
                self._send_json(
                    _make_error(
                        "forbidden_host",
                        f"Refusing non-loopback Host header: {host_hdr!r}",
                    ),
                    status=int(HTTPStatus.FORBIDDEN),
                )
                return False

            origin_hdr = self.headers.get("Origin")
            if not _is_allowed_loopback_origin_header(origin_hdr):
                self._send_json(
                    _make_error(
                        "forbidden_origin",
                        f"Refusing foreign Origin header on loopback Clasp gateway: {origin_hdr!r}",
                    ),
                    status=int(HTTPStatus.FORBIDDEN),
                )
                return False

            sec_site = (self.headers.get("Sec-Fetch-Site") or "").strip().lower()
            if sec_site == "cross-site":
                self._send_json(
                    _make_error(
                        "forbidden_cross_site",
                        "Refusing cross-site browser request to loopback Clasp gateway.",
                    ),
                    status=int(HTTPStatus.FORBIDDEN),
                )
                return False

            return True

        def _serve_static_file(self, base_dir: Path, rel_path: str, *, head_only: bool) -> None:
            cleaned = unquote(rel_path).lstrip("/")
            if not cleaned or "\x00" in cleaned:
                self._send_json(
                    _make_error("not_found", "Resource not found."),
                    status=int(HTTPStatus.NOT_FOUND),
                    head_only=head_only,
                )
                return

            candidate = (base_dir / cleaned).resolve()
            if not candidate.is_relative_to(base_dir) or not candidate.is_file():
                self._send_json(
                    _make_error("not_found", f"Static asset not found: {cleaned}"),
                    status=int(HTTPStatus.NOT_FOUND),
                    head_only=head_only,
                )
                return

            mime = _MIME_TYPES.get(candidate.suffix.lower(), "application/octet-stream")
            self._send_bytes(
                int(HTTPStatus.OK),
                candidate.read_bytes(),
                mime,
                head_only=head_only,
            )

        def _handle_get_or_head(self, *, head_only: bool) -> None:
            if not self._enforce_loopback_headers():
                return

            url_path = urlsplit(self.path).path
            if url_path == "/api/clasp/capabilities":
                self._send_json(gateway.get_capabilities(), head_only=head_only)
                return

            if url_path in ("/", "/index.html"):
                self._serve_static_file(clasp_bench_root, "index.html", head_only=head_only)
                return

            if url_path.startswith("/clasp-bench/"):
                rel = url_path[len("/clasp-bench/") :]
                self._serve_static_file(clasp_bench_root, rel, head_only=head_only)
                return

            if url_path.startswith("/web-demo/"):
                rel = url_path[len("/web-demo/") :]
                self._serve_static_file(web_demo_root, rel, head_only=head_only)
                return

            if url_path.startswith("/renders/"):
                rel = url_path[len("/renders/") :]
                self._serve_static_file(gateway.renders_dir, rel, head_only=head_only)
                return

            self._send_json(
                _make_error("not_found", f"Unknown Clasp route: {url_path}"),
                status=int(HTTPStatus.NOT_FOUND),
                head_only=head_only,
            )

        def do_GET(self) -> None:  # noqa: N802
            self._handle_get_or_head(head_only=False)

        def do_HEAD(self) -> None:  # noqa: N802
            self._handle_get_or_head(head_only=True)

        def do_POST(self) -> None:  # noqa: N802
            if not self._enforce_loopback_headers():
                return

            url_path = urlsplit(self.path).path
            raw_len = self.headers.get("Content-Length")
            try:
                content_len = int(raw_len or "0")
            except ValueError:
                self._send_json(_make_error("invalid_content_length", "Invalid Content-Length"))
                return

            if content_len < 0 or content_len > 16 * 1024 * 1024:
                self._send_json(_make_error("payload_too_large", "JSON body exceeds 16 MiB limit"))
                return

            raw_body = self.rfile.read(content_len) if content_len > 0 else b"{}"
            try:
                body = json.loads(raw_body.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError) as exc:
                self._send_json(_make_error("invalid_json", f"Invalid JSON request body: {exc}"))
                return

            if not isinstance(body, Mapping):
                self._send_json(_make_error("invalid_json", "JSON body must be an object"))
                return

            if url_path == "/api/clasp/voicings":
                resp = gateway.propose_voicings(
                    request_id=body.get("request_id", ""),
                    progression=body.get("progression", []),
                    backend=body.get("backend", "rust"),
                )
                self._send_json(resp)
                return

            if url_path == "/api/clasp/seal-render":
                resp = gateway.seal_render(
                    request_id=body.get("request_id", ""),
                    candidate_id=body.get("candidate_id", ""),
                    notes=body.get("notes", []),
                    body_beats=float(body.get("body_beats", 8.0)),
                    tail_sec=float(body.get("tail_sec", 1.0)),
                    backend=body.get("backend", "rust"),
                    sample_rate=int(body.get("sample_rate", 48_000)),
                    tempo_bpm=float(body.get("tempo_bpm", 120.0)),
                    preset_path=body.get("preset_path"),
                    pad_zones=body.get("pad_zones"),
                    pad_triggers=body.get("pad_triggers"),
                )
                self._send_json(resp)
                return

            if url_path == "/api/clasp/listening-report":
                resp = gateway.submit_listening_report(
                    request_id=body.get("request_id", ""),
                    render_sha256=body.get("render_sha256", ""),
                    actor=body.get("actor", ""),
                    actor_kind=body.get("actor_kind", ""),
                    confirmed_listened=body.get("confirmed_listened", False),
                    start_frame=body.get("start_frame", -1),
                    end_frame=body.get("end_frame", -1),
                    decision=body.get("decision", ""),
                    note=body.get("note", ""),
                )
                self._send_json(resp)
                return

            self._send_json(
                _make_error("not_found", f"Unknown POST endpoint: {url_path}"),
                status=int(HTTPStatus.NOT_FOUND),
            )

    httpd = ThreadingHTTPServer(("127.0.0.1", int(port)), _ClaspRequestHandler)
    return ClaspWorkbenchServer(gateway, httpd, start_thread=start_thread)


def main(argv: Sequence[str] | None = None) -> None:
    parser = argparse.ArgumentParser(
        description="Launch the loopback-only DspLab Clasp Voicing & Audition Workbench."
    )
    parser.add_argument(
        "--work-dir",
        type=Path,
        default=None,
        help="Workspace directory for idempotent request journals, sealed WAV renders, and reports.",
    )
    parser.add_argument(
        "--port",
        type=int,
        default=8788,
        help="Loopback TCP port on 127.0.0.1 (pass 0 for an ephemeral port).",
    )
    args = parser.parse_args(list(argv) if argv is not None else None)

    if args.work_dir is not None:
        work_dir = args.work_dir
        server = start_clasp_workbench(work_dir, port=args.port, start_thread=False, quiet=False)
        print(f"Clasp Voicing & Audition Workbench listening on {server.base_url}")
        print(f"Workspace store: {server.gateway.work_dir}")
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
        finally:
            server.close()
    else:
        with tempfile.TemporaryDirectory(prefix="dsplab_clasp_workbench_") as tmp:
            server = start_clasp_workbench(tmp, port=args.port, start_thread=False, quiet=False)
            print(f"Clasp Voicing & Audition Workbench listening on {server.base_url}")
            print(f"Ephemeral workspace store: {server.gateway.work_dir}")
            try:
                server.serve_forever()
            except KeyboardInterrupt:
                pass
            finally:
                server.close()


if __name__ == "__main__":
    main()
