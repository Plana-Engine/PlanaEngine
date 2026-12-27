#!/usr/bin/env python3
"""Prints the reproduction info inside an engine capture PNG or recording (ARCHITECTURE 3.7, Capture Metadata).

    python scripts/capture/capture_info.py scratch/captures/screenshot_20261203_183000.png

Every PNG the engine saves (PrtScr in a window, agent render_capture, plana --capture) holds a `plana_capture` iTXt
chunk with JSON: build commit/config, scene, Frame/SimTick, random seed, the active camera's Transform/Camera,
timeline times and engine Tuning. A recording (.mp4 and the .png beside it) also holds `Recording`: the camera, game
time and entity positions every tenth of a second, the input, the log and the replay. To put that view back in a
running engine, copy the file under scratch/captures/ and call the agent tool capture_restore with Path
"capture/<name>.png"; replay_play runs the play of a recording again. Standard library only; exits 1 when the file has
no capture metadata.
"""

import argparse
import json
import struct
import sys

CHUNK_KEY = b"plana_capture"
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
MP4_OWNER = CHUNK_KEY.ljust(16, b"\x00")


def read_mp4_metadata(data):
    """Returns the metadata dict of a recording: a `uuid` box the engine adds after the last one."""
    offset = 0
    while offset + 8 <= len(data):
        (size,) = struct.unpack(">I", data[offset : offset + 4])
        if size == 1:
            (size,) = struct.unpack(">Q", data[offset + 8 : offset + 16])
        if size < 8:
            return None
        if data[offset + 4 : offset + 24] == b"uuid" + MP4_OWNER:
            return json.loads(data[offset + 24 : offset + size].decode("utf-8"))
        offset += size
    return None


def read_capture_metadata(path):
    """Returns the metadata dict of a capture PNG or recording, or None when it has none."""
    with open(path, "rb") as handle:
        data = handle.read()
    if data[4:8] == b"ftyp":
        return read_mp4_metadata(data)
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
    parser.add_argument("file", help="capture PNG or recording path")
    args = parser.parse_args(argv)
    metadata = read_capture_metadata(args.file)
    if metadata is None:
        print(f"{args.file}: no plana_capture metadata", file=sys.stderr)
        return 1
    sys.stdout.reconfigure(encoding="utf-8")  # Windows has another one for a pipe.
    print(json.dumps(metadata, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
