#!/usr/bin/env python3
"""Prints the reproduction info inside an engine capture PNG (ARCHITECTURE 3.6, Capture Metadata).

    python scripts/capture_info.py scratch/captures/screenshot_20261203_183000.png

Every PNG the engine saves (PrtScr in a window, agent render.capture, plana --capture) holds a `plana_capture`
iTXt chunk with JSON: build commit/config, scene, frame/sim_tick, the active camera's Transform/Camera, timeline
times and engine Tuning. To put that view back in a running engine, copy the PNG under scratch/captures/ and call the
agent tool capture_restore with path "captures/<name>.png". Standard library only; exits 1 when the file has no
capture metadata.
"""

import argparse
import json
import struct
import sys

CHUNK_KEY = b"plana_capture"
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def read_capture_metadata(path):
    """Returns the metadata dict of a capture PNG, or None when it has none."""
    with open(path, "rb") as handle:
        data = handle.read()
    if not data.startswith(PNG_SIGNATURE):
        return None
    offset = len(PNG_SIGNATURE)
    while offset + 12 <= len(data):
        (length,) = struct.unpack(">I", data[offset : offset + 4])
        kind = data[offset + 4 : offset + 8]
        body = data[offset + 8 : offset + 8 + length]
        offset += 12 + length
        if kind == b"IEND":
            break
        if kind not in (b"iTXt", b"tEXt"):
            continue
        key, _, rest = body.partition(b"\x00")
        if key != CHUNK_KEY:
            continue
        if kind == b"iTXt":
            # compression flag, compression method, language tag\0, translated keyword\0, text
            if len(rest) < 2 or rest[0] != 0:
                return None
            rest = rest[2:].split(b"\x00", 2)[2]
            text = rest.decode("utf-8")
        else:
            text = rest.decode("latin-1")
        return json.loads(text)
    return None


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("png", help="capture PNG path")
    args = parser.parse_args(argv)
    metadata = read_capture_metadata(args.png)
    if metadata is None:
        print(f"{args.png}: no plana_capture metadata", file=sys.stderr)
        return 1
    print(json.dumps(metadata, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
