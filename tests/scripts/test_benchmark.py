"""Tests for scripts/capture/benchmark.py: which answers belong to a measurement, what fails it, and
what a comparison tells."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts" / "capture"))
import benchmark


def numbers(frames, total_ms, gpu_ms=None):
    gpu = {"graphics_active": True} if gpu_ms is None else {"graphics_active": True, "frame_time_ms": gpu_ms}
    return {
        "frame_wall_time_ms": {"timed_frames": frames, "total_ms": total_ms, "recent_p99_ms": 1.0},
        "ticks": {"avg_tick_ms": 1.0},
        "gpu": gpu,
    }


def judge(before, after, instances=1):
    measurement = benchmark.Measurement("scene", [], [], 1)
    return benchmark.judge(benchmark.Result(measurement, before, [], after, {"instances": instances}), 60.0, 6.0)


class BenchmarkTests(unittest.TestCase):
    def test_each_measurement_gets_the_answers_around_its_own_commands(self):
        for name in ("pbr", "toon", "escape", "showcase/explosion/night"):
            for bench in map(benchmark.with_samples, benchmark.benchmarks_of(name, 27)):
                requests = benchmark.requests_of(bench)
                results = benchmark.results_of(bench, requests)
                self.assertEqual([result[0] for result in results], bench.measurements)
                for measurement, before, answers, after, drawn in results:
                    between = requests[before["id"] + 1 : after["id"]]
                    self.assertEqual([(call["method"], call["params"]) for call in between], measurement.commands)
                    self.assertEqual(answers, between)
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

    def test_a_comparison_reads_the_graphics_card_in_many_frames(self):
        def sample(**passes):
            drawn = [{"name": name, "duration_ms": ms} for name, ms in passes.items()]
            return {"gpu": {"frame_time_ms": sum(passes.values()), "passes": drawn}}

        after = {
            **sample(sky=1.0),
            "frame_wall_time_ms": {"recent_p50_ms": 4.0, "recent_p95_ms": 5.0},
            "ticks": {"avg_tick_ms": 1.0},
            "memory": {"gpu_used_mb": 300.0, "gpu_parts": [{"name": "depth", "mb": 15.8}]},
        }
        drawn = {"instances": 3, "triangles": 40}
        answers = [{"tick": 1}, sample(sky=1.0, fog=2.0), sample(sky=5.0, fog=4.0)]
        round_ = benchmark.summarize(benchmark.Result(None, {}, answers, after, drawn))
        self.assertEqual(round_["numbers"]["GPU, ms"], 3.0)
        self.assertEqual(round_["passes"], {"sky": 1.0, "fog": 2.0})
        self.assertEqual(round_["memory"], {"depth": 15.8})
        self.assertNotIn("GPU memory reserved, MB", round_["numbers"])

    def test_a_comparison_shows_the_noise_and_the_largest_changes_first(self):
        def round_of(frame_ms, tick_ms, **memory):
            numbers = {"frame p50, ms": frame_ms, "tick, ms": tick_ms, "instances": 3}
            return {"numbers": numbers, "passes": {"sky": 1.0}, "memory": memory}

        before = [
            round_of(4.0, 0.1, depth=16.0, bloom=5.0, old=1.0),
            round_of(4.4, 0.3, depth=16.0, bloom=5.0, old=1.0),
        ]
        after = [round_of(2.0, 0.2, depth=8.0, bloom=5.0, new=2.0), round_of(2.2, 0.4, depth=8.0, bloom=5.0, new=2.0)]
        expected = [
            "  frame p50, ms: 4.20 (4.00 to 4.40) -> 2.10 (2.00 to 2.20)  -50.0%",
            "  tick, ms: 0.20 (0.10 to 0.30) -> 0.30 (0.20 to 0.40)  noise",
            "  instances: 3.00 (3.00 to 3.00) -> 3.00 (3.00 to 3.00)  same",
            "GPU passes, ms: no change",
            "GPU memory, MB, largest changes:",
            "  depth: 16.0 (16.0 to 16.0) -> 8.0 (8.0 to 8.0)  -50.0%",
            "  new: 0.0 (0.0 to 0.0) -> 2.0 (2.0 to 2.0)  new",
            "  old: 1.0 (1.0 to 1.0) -> 0.0 (0.0 to 0.0)  -100.0%",
        ]
        self.assertEqual(benchmark.describe_change(before, after), expected)
        # A commit from before perf_inspect told what the memory is for.
        for entry in before:
            entry["memory"] = {}
        self.assertEqual(benchmark.describe_change(before, after), expected[:4])


if __name__ == "__main__":
    unittest.main()
