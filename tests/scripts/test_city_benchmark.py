"""Tests for scripts/capture/city_benchmark.py: what fails a drive through the city."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts" / "capture"))
import city_benchmark


def sample(**changed):
    numbers = {"frame_ms": 8.0, "gpu_ms": 4.0, "gpu_mb": 4000.0, "process_mb": 3000.0, **changed}
    return {
        "frame_wall_time_ms": {"max_ms": numbers["frame_ms"]},
        "gpu": {"frame_time_ms": numbers["gpu_ms"]},
        "memory": {"gpu_used_mb": numbers["gpu_mb"], "process_mb": numbers["process_mb"]},
    }


def failures(samples, still_things=145_000, played_sec=60.0):
    whole = {"real_sec": 60.0, "played_sec": played_sec, "frames": 6000}
    verdicts = city_benchmark.judge(still_things, samples, whole)
    return [what for what, _, is_good in verdicts if not is_good]


class CityBenchmarkTests(unittest.TestCase):
    smooth = [sample()] * 8

    def test_a_smooth_drive_passes(self):
        self.assertEqual(failures(self.smooth), [])

    def test_one_late_frame_a_wait_and_a_leak_each_fail(self):
        late = [*self.smooth, sample(frame_ms=17.0)]
        self.assertEqual(failures(late), ["slowest frame", "samples with a late frame"])
        self.assertEqual(failures(self.smooth, played_sec=59.5), ["time that the game stood still"])
        self.assertEqual(failures([*self.smooth, sample(gpu_mb=4500.0)]), ["graphics memory over time"])
        self.assertEqual(failures([*self.smooth, sample(process_mb=4000.0)]), ["process memory over time"])
        self.assertEqual(failures(self.smooth, still_things=99_999), ["still things"])

    def test_a_card_that_tells_no_numbers_does_not_pass(self):
        silent = [sample(gpu_ms=0.0, gpu_mb=0.0)] * 9
        self.assertEqual(failures(silent), ["graphics card, p99", "graphics memory"])


if __name__ == "__main__":
    unittest.main()
