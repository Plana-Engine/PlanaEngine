#!/usr/bin/env python3
"""Formats (or checks) repository JSON data files in the canonical layout.

    python3 scripts/check/format_json.py            # rewrite files in place
    python3 scripts/check/format_json.py --check    # exit 1 if any file is not canonical (used by CI)
    python3 scripts/check/format_json.py [--check] -- <files...>   # only the given files

The engine writes the same layout (engine/core/src/CanonicalJson.cpp), so an Editor save, a Blender
export, and an AI edit of the same data produce byte-identical text and git diffs/merges stay line-local.
Keep the two implementations in sync. Rules:
- 2-space indent, LF, one trailing newline, UTF-8 kept as is.
- Object keys: the keys in LEAD_KEYS first (they say what the object is), in that order; then one-line
  values (scalars, empty containers, arrays of scalars), then multi-line values; each group sorted by key.
- Arrays of scalars on one line: [1.0, 2.0, 3.0].
- Floats: shortest text that reads back to the same 32-bit float when the value is exactly a float,
  otherwise to the same double; always with '.' or an exponent; fixed notation for exponents -5..15.

Import it as a module (`from format_json import to_canonical_text`) from other Python tools that write
JSON into the repository.
"""

from __future__ import annotations

import json
import math
import struct
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]

INCLUDE_PREFIXES = ("content/", "games/", "tests/scenes/")
EXCLUDE_PREFIXES = ("content/local/", "content/external/")

MIN_FIXED_EXPONENT = -5
MAX_FIXED_EXPONENT = 15

LEAD_KEYS = ("schema_version", "name", "type", "do", "tool")


def _is_exact_f32(value: float) -> bool:
    try:
        return struct.unpack("<f", struct.pack("<f", value))[0] == value
    except OverflowError:
        return False


def _to_f32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", value))[0]


def _shortest_scientific(value: float, as_f32: bool) -> str:
    max_precision = 8 if as_f32 else 16
    text = ""
    for precision in range(max_precision + 1):
        text = f"{value:.{precision}e}"
        parsed = float(text)
        if as_f32:
            try:
                parsed = _to_f32(parsed)
            except OverflowError:
                continue
        if parsed == value:
            break
    return text


def format_float(value: float) -> str:
    if not math.isfinite(value):
        return "null"
    if value == 0.0:
        return "0.0"
    negative = value < 0.0
    magnitude = abs(value)
    scientific = _shortest_scientific(magnitude, _is_exact_f32(magnitude))
    mantissa, exponent_text = scientific.split("e")
    digits = mantissa.replace(".", "").rstrip("0") or "0"
    exponent = int(exponent_text)

    out = "-" if negative else ""
    if MIN_FIXED_EXPONENT <= exponent <= MAX_FIXED_EXPONENT:
        if exponent >= 0:
            integer_length = exponent + 1
            if len(digits) <= integer_length:
                out += digits + "0" * (integer_length - len(digits)) + ".0"
            else:
                out += digits[:integer_length] + "." + digits[integer_length:]
        else:
            out += "0." + "0" * (-exponent - 1) + digits
    else:
        out += digits[0] + "." + (digits[1:] or "0") + "e" + str(exponent)
    return out


def _is_scalar(value) -> bool:
    return not isinstance(value, (dict, list))


def _fits_on_one_line(value) -> bool:
    if _is_scalar(value) or len(value) == 0:
        return True
    return isinstance(value, list) and all(_is_scalar(element) for element in value)


def _scalar_text(value) -> str:
    if isinstance(value, bool) or value is None:
        return json.dumps(value)
    if isinstance(value, float):
        return format_float(value)
    if isinstance(value, int):
        return str(value)
    return json.dumps(value, ensure_ascii=False)


def _key_bytes(key: str) -> bytes:
    return key.encode("utf-8")


def _entry_order(item):
    key, child = item
    lead = LEAD_KEYS.index(key) if key in LEAD_KEYS else len(LEAD_KEYS)
    return (lead, not _fits_on_one_line(child), _key_bytes(key))


def _write(value, indent: int, out: list[str]) -> None:
    if _is_scalar(value):
        out.append(_scalar_text(value))
        return
    if len(value) == 0:
        out.append("{}" if isinstance(value, dict) else "[]")
        return
    if isinstance(value, list) and _fits_on_one_line(value):
        out.append("[" + ", ".join(_scalar_text(element) for element in value) + "]")
        return

    child_pad = " " * (indent + 2)
    if isinstance(value, list):
        out.append("[\n")
        for index, element in enumerate(value):
            out.append(child_pad)
            _write(element, indent + 2, out)
            out.append(",\n" if index + 1 < len(value) else "\n")
        out.append(" " * indent + "]")
        return

    entries = sorted(value.items(), key=_entry_order)
    out.append("{\n")
    for index, (key, child) in enumerate(entries):
        out.append(child_pad + json.dumps(key, ensure_ascii=False) + ": ")
        _write(child, indent + 2, out)
        out.append(",\n" if index + 1 < len(entries) else "\n")
    out.append(" " * indent + "}")


def _reject_duplicate_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate key {key!r}")
        result[key] = value
    return result


def to_canonical_text(value) -> str:
    out: list[str] = []
    _write(value, 0, out)
    out.append("\n")
    return "".join(out)


def canonicalize_text(text: str) -> str:
    return to_canonical_text(json.loads(text, object_pairs_hook=_reject_duplicate_keys))


def write_canonical(path: Path | str, value) -> None:
    Path(path).write_text(to_canonical_text(value), encoding="utf-8", newline="\n")


def _default_files() -> list[str]:
    listed = subprocess.run(
        ["git", "ls-files", "-z", "--", "*.json"],
        cwd=REPO_ROOT,
        check=True,
        capture_output=True,
    ).stdout.decode("utf-8")
    return [
        name
        for name in listed.split("\0")
        if name.startswith(INCLUDE_PREFIXES) and not name.startswith(EXCLUDE_PREFIXES)
    ]


def main(argv: list[str]) -> int:
    check = False
    files: list[str] | None = None
    index = 0
    while index < len(argv):
        arg = argv[index]
        if arg == "--check":
            check = True
        elif arg == "--":
            files = [name for name in argv[index + 1 :] if name.endswith(".json")]
            break
        else:
            print(f"usage: {sys.argv[0]} [--check] [-- files...]", file=sys.stderr)
            return 2
        index += 1
    if files is None:
        files = _default_files()

    bad: list[str] = []
    for name in files:
        path = Path(name) if Path(name).is_absolute() else REPO_ROOT / name
        original = path.read_text(encoding="utf-8")
        try:
            formatted = canonicalize_text(original)
        except ValueError as error:
            print(f"error: {name}: {error}", file=sys.stderr)
            return 1
        if formatted == original:
            continue
        if check:
            bad.append(name)
        else:
            path.write_text(formatted, encoding="utf-8", newline="\n")
            print(f"formatted {name}")

    if bad:
        for name in bad:
            print(f"not canonical: {name}", file=sys.stderr)
        print(
            f"error: {len(bad)} JSON file(s) not in canonical form. Run python3 scripts/check/format_json.py.",
            file=sys.stderr,
        )
        return 1
    if check:
        print(f"format_json: {len(files)} files OK")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
