#!/usr/bin/env python3
"""Test for scripts/encode_movie.py (CTest `plana_encode_movie_test`): reads movie.json of a plana --write-movie
folder and builds the ffmpeg command. Standard library only; does not run ffmpeg or the engine."""

import json
import os
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import encode_movie  # noqa: E402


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
            command = encode_movie.build_command(directory, description, "out.mp4", crf=20)
            self.assertEqual(command[0], "ffmpeg")
            self.assertEqual(command[command.index("-framerate") + 1], "60")
            inputs = [command[index + 1] for index, value in enumerate(command) if value == "-i"]
            self.assertEqual(inputs, [os.path.join(directory, "frame_%06d.png"), os.path.join(directory, "audio.wav")])
            self.assertEqual(command[command.index("-crf") + 1], "20")
            self.assertIn("-shortest", command)
            self.assertEqual(command[-1], "out.mp4")

    def test_fractional_frame_rate_is_kept(self):
        with tempfile.TemporaryDirectory() as directory:
            write_description(directory, frame_rate=29.97)
            command = encode_movie.build_command(directory, encode_movie.read_description(directory), "out.mp4")
            self.assertEqual(command[command.index("-framerate") + 1], "29.97")

    def test_missing_or_incomplete_description_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaises(ValueError):
                encode_movie.read_description(directory)
            write_description(directory)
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


if __name__ == "__main__":
    unittest.main()
