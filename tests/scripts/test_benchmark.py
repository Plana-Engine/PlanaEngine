#!/usr/bin/env python3
"""Test for scripts/capture/benchmark.py: it measures only the frames after the warm-up, and those of each playtest."""

import os
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(ROOT, "scripts", "capture"))
import benchmark  # noqa: E402


def look(total_ms, frames, gpu_ms):
    return {"FrameWallTimeMs": {"TotalMs": total_ms, "TimedFrames": frames}, "Gpu": {"FrameTimeMs": gpu_ms}}


class BenchmarkTest(unittest.TestCase):
    def test_it_looks_after_the_warm_up_after_each_sample_and_after_each_playtest(self):
        methods = [call["method"] for call in benchmark.requests(["game://playtests/a.playtest.json"], 180, 60)]
        self.assertEqual(methods.count("perf_inspect"), 1 + benchmark.SAMPLES + 1)
        self.assertEqual(methods[-2:], ["playtest_run", "perf_inspect"])

    def test_slow_first_frames_and_one_slow_frame_of_the_gpu_do_not_count(self):
        looks = [look(9000.0, 60, 300.0)]
        looks += [look(9000.0 + 200.0 * at, 60 + 20 * at, 40.0 if at == 3 else 5.0) for at in range(1, 10)]
        looks.append(look(looks[-1]["FrameWallTimeMs"]["TotalMs"] + 2000.0, 240 + 100, 5.0))
        times = {what: time_ms for what, (time_ms, _) in benchmark.measure(looks).items()}
        self.assertEqual(times, {"scene, frame": 10.0, "scene, GPU": 5.0, "playtest, frame": 20.0})

    def test_the_games_and_their_playtests_are_found(self):
        self.assertIn("horror_sample", benchmark.games())
        self.assertEqual(benchmark.playtests("horror_sample"), ["game://playtests/escape.playtest.json"])


if __name__ == "__main__":
    unittest.main()
