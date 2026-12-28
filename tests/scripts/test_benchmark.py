"""Tests for scripts/capture/benchmark.py: which answers belong to a measurement, and what fails it."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts" / "capture"))
import benchmark


def numbers(frames, total_ms, gpu_ms=None):
    gpu = {"GraphicsActive": True} if gpu_ms is None else {"GraphicsActive": True, "FrameTimeMs": gpu_ms}
    return {
        "FrameWallTimeMs": {"TimedFrames": frames, "TotalMs": total_ms, "RecentP99Ms": 1.0},
        "Ticks": {"AvgTickMs": 1.0},
        "Gpu": gpu,
    }


def judge(before, after, instances=1):
    measurement = benchmark.Measurement("scene", [], [], 1)
    return benchmark.judge((measurement, before, after, {"Instances": instances}), 60.0, 6.0)


class BenchmarkTests(unittest.TestCase):
    def test_each_measurement_gets_the_answers_around_its_own_commands(self):
        for name in ("pbr", "toon", "escape"):
            for bench in benchmark.benchmarks_of(name, 7):
                requests = benchmark.requests_of(bench)
                results = benchmark.results_of(bench, requests)
                self.assertEqual([result[0] for result in results], bench.measurements)
                for measurement, before, after, drawn in results:
                    between = requests[before["id"] + 1 : after["id"]]
                    self.assertEqual([(call["method"], call["params"]) for call in between], measurement.commands)
                    self.assertEqual((before["method"], after["method"]), ("perf_inspect", "perf_inspect"))
                    self.assertEqual(drawn["method"], "engine_state")

    def test_only_the_measured_frames_count(self):
        line, problems = judge(numbers(30, 9000.0), numbers(130, 10000.0, 4.0))
        self.assertIn("100 frames, 10.00 ms (100 FPS)", line)
        self.assertEqual(problems, [])

    def test_slow_or_empty_frames_fail(self):
        before = numbers(0, 0.0)
        self.assertIn("below 60", judge(before, numbers(10, 200.0, 4.0))[1][0])
        self.assertIn("above 6", judge(before, numbers(10, 50.0, 7.0))[1][0])
        self.assertIn("gives no times", judge(before, numbers(10, 50.0))[1][0])
        self.assertIn("drew 0 instances", judge(before, numbers(10, 50.0, 4.0), instances=0)[1][0])


if __name__ == "__main__":
    unittest.main()
