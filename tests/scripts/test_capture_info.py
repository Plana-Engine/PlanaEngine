#!/usr/bin/env python3
"""Test for scripts/capture/capture_info.py (CTest `plana_capture_info_test`): reads the plana_capture iTXt chunk the
engine writes (render::EncodePng) and reports PNGs without one. Standard library only; no engine run."""

import os
import struct
import sys
import tempfile
import unittest
import zlib

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts", "capture"))
import capture_info  # noqa: E402


def chunk(tag, payload):
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload))


def write_png(path, text_chunks):
    raw = b"".join(b"\x00" + b"\x10\x20\x30" * 2 for _ in range(2))
    body = chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw))
    for tag, payload in text_chunks:
        body += chunk(tag, payload)
    with open(path, "wb") as handle:
        handle.write(capture_info.PNG_SIGNATURE + body + chunk(b"IEND", b""))


class CaptureInfoTest(unittest.TestCase):
    def test_reads_itxt_metadata(self):
        text = '{"scene": "game://scenes/무대.scene.json", "version": 1}'
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "shot.png")
            itxt = b"plana_capture\x00\x00\x00\x00\x00" + text.encode("utf-8")
            write_png(path, [(b"tEXt", b"LodePNG\x00x"), (b"iTXt", itxt)])
            self.assertEqual(
                capture_info.read_capture_metadata(path), {"scene": "game://scenes/무대.scene.json", "version": 1}
            )
            self.assertEqual(capture_info.main([path]), 0)

    def test_reads_recording_metadata(self):
        text = b'{"version": 2, "recording": {"frames": 3}}'
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "play.mp4")
            boxes = struct.pack(">I", 12) + b"ftypisom" + struct.pack(">IIQ", 1, 0x6D646174, 20) + b"data"
            with open(path, "wb") as handle:
                handle.write(boxes)
            self.assertIsNone(capture_info.read_capture_metadata(path))
            with open(path, "ab") as handle:
                handle.write(struct.pack(">I", 24 + len(text)) + b"uuid" + capture_info.MP4_OWNER + text)
            self.assertEqual(capture_info.read_capture_metadata(path)["recording"], {"frames": 3})

    def test_png_without_metadata(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "plain.png")
            write_png(path, [])
            self.assertIsNone(capture_info.read_capture_metadata(path))
            self.assertEqual(capture_info.main([path]), 1)


if __name__ == "__main__":
    unittest.main()
