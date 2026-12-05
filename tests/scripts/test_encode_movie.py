#!/usr/bin/env python3
"""Test for scripts/encode_movie.py (CTest `plana_encode_movie_test`): reads movie.json of a plana --write-movie
folder and builds the ffmpeg command. Standard library only; does not run ffmpeg or the engine."""

import json
import os
import shutil
import struct
import sys
import tempfile
import unittest
import wave
import zlib

sys.dont_write_bytecode = True
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import encode_movie  # noqa: E402


def write_png(path, width, height, rgb):
    def chunk(tag, payload):
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload))

    raw = b"".join(b"\x00" + bytes(rgb) * width for _ in range(height))
    with open(path, "wb") as handle:
        handle.write(b"\x89PNG\r\n\x1a\n")
        handle.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)))
        handle.write(chunk(b"IDAT", zlib.compress(raw)))
        handle.write(chunk(b"IEND", b""))


def write_movie_folder(directory, frame_count, rgb):
    """A small folder shaped like plana --write-movie output: 16x16 frames, 60 fps, silent stereo audio."""
    os.makedirs(directory)
    for index in range(frame_count):
        write_png(os.path.join(directory, f"frame_{index:06d}.png"), 16, 16, rgb)
    with wave.open(os.path.join(directory, "audio.wav"), "wb") as audio:
        audio.setnchannels(2)
        audio.setsampwidth(2)
        audio.setframerate(48000)
        audio.writeframes(b"\x00\x00" * 2 * 800 * frame_count)
    write_description(directory, frame_count=frame_count)


def write_description(directory, **overrides):
    description = {
        "frame_rate": 60.0,
        "frame_count": 900,
        "frame_pattern": "frame_%06d.png",
        "audio_path": "audio.wav",
    }
    description.update(overrides)
    with open(os.path.join(directory, "movie.json"), "w", encoding="utf-8") as handle:
        json.dump(description, handle)


class EncodeMovieTest(unittest.TestCase):
    def test_command_uses_frame_rate_and_folder_files(self):
        with tempfile.TemporaryDirectory() as directory:
            write_description(directory)
            description = encode_movie.read_description(directory)
            command = encode_movie.build_command([directory], [description], "out.mp4", crf=20)
            self.assertEqual(command[0], "ffmpeg")
            self.assertEqual(command[command.index("-framerate") + 1], "60")
            inputs = [command[index + 1] for index, value in enumerate(command) if value == "-i"]
            self.assertEqual(inputs, [os.path.join(directory, "frame_%06d.png"), os.path.join(directory, "audio.wav")])
            self.assertEqual(command[command.index("-crf") + 1], "20")
            self.assertIn("-shortest", command)
            self.assertEqual(command[-1], "out.mp4")

    def test_side_by_side_and_half_speed(self):
        with tempfile.TemporaryDirectory() as parent:
            left = os.path.join(parent, "left")
            right = os.path.join(parent, "right")
            for directory in (left, right):
                os.makedirs(directory)
                write_description(directory)
            descriptions = [encode_movie.read_description(left), encode_movie.read_description(right)]
            command = encode_movie.build_command([left, right], descriptions, "out.mp4", speed=0.5)
            self.assertEqual(command[command.index("-framerate") + 1], "30")
            self.assertIn("[0:v][1:v]hstack=inputs=2:shortest=1[v]", command)
            self.assertIn("-an", command)
            self.assertNotIn(os.path.join(left, "audio.wav"), command)

            with open(os.path.join(right, "movie.json"), "w", encoding="utf-8") as handle:
                json.dump({**descriptions[1], "frame_rate": 30.0}, handle)
            with self.assertRaises(ValueError):
                encode_movie.build_command(
                    [left, right], [descriptions[0], encode_movie.read_description(right)], "out.mp4"
                )
            with self.assertRaises(ValueError):
                encode_movie.build_command([left], descriptions[:1], "out.mp4", speed=0)
            self.assertEqual(encode_movie.main([left, right, "--print-command"]), 1)

    def test_fractional_frame_rate_is_kept(self):
        with tempfile.TemporaryDirectory() as directory:
            write_description(directory, frame_rate=29.97)
            description = encode_movie.read_description(directory)
            command = encode_movie.build_command([directory], [description], "out.mp4")
            self.assertEqual(command[command.index("-framerate") + 1], "29.97")

    def test_missing_or_incomplete_description_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaises(ValueError):
                encode_movie.read_description(directory)
            with open(os.path.join(directory, "movie.json"), "w", encoding="utf-8") as handle:
                json.dump({"frame_rate": 60}, handle)
            with self.assertRaises(ValueError):
                encode_movie.read_description(directory)
            self.assertEqual(encode_movie.main([directory]), 1)

    def test_print_command_defaults_output_beside_folder(self):
        with tempfile.TemporaryDirectory() as parent:
            directory = os.path.join(parent, "clip")
            os.makedirs(directory)
            write_description(directory)
            self.assertEqual(encode_movie.main([directory, "--print-command"]), 0)

    def test_missing_ffmpeg_is_reported(self):
        with tempfile.TemporaryDirectory() as directory:
            write_description(directory)
            self.assertEqual(encode_movie.main([directory, "--ffmpeg", "no-such-ffmpeg-binary"]), 1)

    @unittest.skipIf(shutil.which("ffmpeg") is None, "ffmpeg is not installed")
    def test_ffmpeg_encodes_side_by_side_and_slow(self):
        with tempfile.TemporaryDirectory() as parent:
            left = os.path.join(parent, "left")
            right = os.path.join(parent, "right")
            write_movie_folder(left, 6, (200, 30, 30))
            write_movie_folder(right, 6, (30, 30, 200))
            single = os.path.join(parent, "single.mp4")
            both = os.path.join(parent, "both.mp4")
            slow = os.path.join(parent, "slow.mp4")
            self.assertEqual(encode_movie.main([left, "--output", single]), 0)
            self.assertEqual(encode_movie.main([left, right, "--output", both]), 0)
            self.assertEqual(encode_movie.main([left, right, "--output", slow, "--speed", "0.5"]), 0)
            for path in (single, both, slow):
                self.assertGreater(os.path.getsize(path), 0)


if __name__ == "__main__":
    unittest.main()
