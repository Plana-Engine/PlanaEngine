#!/usr/bin/env python3
"""Test for scripts/ci/quality_trend.py (CTest `plana_quality_trend_test`): the parts that turn GitHub and git data
into numbers, on hand-made inputs. No network, git history or Node.js needed. Standard library only.
"""

import datetime
import pathlib
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import quality_trend as trend  # noqa: E402


def run(branch: str, created: str, conclusion: str | None, event: str = "pull_request") -> dict:
    return {"event": event, "head_branch": branch, "created_at": created, "conclusion": conclusion}


class RegressionLines(unittest.TestCase):
    def test_reads_every_number_on_the_line(self) -> None:
        body = "Fix the bowed head.\n\nFixes-regression-from: #212, #207\n"
        self.assertEqual(trend.regression_sources(body), [212, 207])

    def test_case_and_spacing_do_not_matter(self) -> None:
        self.assertEqual(trend.regression_sources("  fixes-regression-from:   #5"), [5])

    def test_mentions_elsewhere_are_not_regressions(self) -> None:
        self.assertEqual(trend.regression_sources("Follows #12. Regression from #3 is unrelated."), [])
        self.assertEqual(trend.regression_sources(None), [])


class PullRequestRuns(unittest.TestCase):
    def test_first_finished_run_skips_cancelled_ones(self) -> None:
        runs = [
            run("b", "2026-12-01T00:02:00Z", "success"),
            run("b", "2026-12-01T00:00:00Z", "cancelled"),
            run("b", "2026-12-01T00:01:00Z", "failure"),
        ]
        self.assertEqual(trend.first_finished_conclusion(runs), "failure")
        self.assertIsNone(trend.first_finished_conclusion([run("b", "2026-12-01T00:00:00Z", "cancelled")]))

    def test_runs_match_branch_and_time_window(self) -> None:
        pull = {"head": {"ref": "b"}, "created_at": "2026-12-01T00:00:00Z", "closed_at": "2026-12-01T01:00:00Z"}
        runs = [
            run("b", "2026-12-01T00:30:00Z", "success"),
            run("b", "2026-12-01T02:00:00Z", "failure"),  # a later PR reusing the branch name
            run("other", "2026-12-01T00:30:00Z", "failure"),
            run("b", "2026-12-01T00:40:00Z", "success", event="push"),
        ]
        self.assertEqual(trend.runs_of_pull_request(pull, runs), [runs[0]])


class CiCost(unittest.TestCase):
    def test_flaky_commit_needs_failure_and_success_on_same_code(self) -> None:
        runs = [
            {"head_sha": "a", "conclusion": "failure"},
            {"head_sha": "a", "conclusion": "success"},
            {"head_sha": "b", "conclusion": "failure"},
            {"head_sha": "c", "conclusion": "success", "run_attempt": 2},
            {"head_sha": "d", "conclusion": "success", "run_attempt": 2},
            {"head_sha": "e", "conclusion": "cancelled"},
            {"head_sha": "e", "conclusion": "success"},
        ]
        self.assertEqual(trend.flaky_commits(runs, lambda run: run["head_sha"] == "c"), {"a", "c"})

    def test_minutes_and_slowest_tenth(self) -> None:
        run_record = {"run_started_at": "2026-12-01T00:00:00Z", "updated_at": "2026-12-01T00:21:30Z"}
        self.assertEqual(trend.run_minutes(run_record), 21.5)
        self.assertEqual(trend.percentile([float(v) for v in range(1, 11)], 0.9), 10.0)
        self.assertEqual(trend.percentile([5.0], 0.9), 5.0)


class Periods(unittest.TestCase):
    def test_weeks_start_on_monday_in_kst(self) -> None:
        # Sunday 2026-12-06 16:00 UTC is Monday 01:00 in Korea.
        moment = datetime.datetime(2026, 12, 6, 16, 0, tzinfo=datetime.timezone.utc)
        self.assertEqual(trend.period_start(moment, "week"), datetime.date(2026, 12, 7))
        self.assertEqual(trend.period_start(moment, "day"), datetime.date(2026, 12, 7))
        earlier = datetime.datetime(2026, 12, 5, 3, 0, tzinfo=datetime.timezone.utc)
        self.assertEqual(trend.period_start(earlier, "week"), datetime.date(2026, 11, 30))

    def test_row_percentages_and_regression_rate(self) -> None:
        period = trend.Period(datetime.date(2026, 12, 1), pull_numbers=[1, 2, 3, 4])
        period.first_finished, period.first_pass, period.with_failure = 4, 3, 2
        period.regressions = [(9, 1)]
        row = period.row()
        self.assertEqual(row["first_ci_pass_percent"], 75)
        self.assertEqual(row["failed_run_percent"], 50)
        self.assertEqual(row["regressions_per_100_pull_requests"], 25.0)
        self.assertIsNone(row["extra_commits_per_pull_request"])


class CodeMetrics(unittest.TestCase):
    def test_counts_sources_tests_and_exemptions(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = pathlib.Path(folder)
            (root / "engine" / "render" / "src").mkdir(parents=True)
            (root / "tests").mkdir()
            big = "// NOLINTNEXTLINE(readability-function-size)\n" + "int X;\n" * 2100
            (root / "engine" / "render" / "src" / "Big.cpp").write_text(big)
            (root / "engine" / "render" / "src" / "Small.h").write_text("int Y;\n" * 400)
            (root / "engine" / "render" / "src" / "Notes.md").write_text("not code\n" * 5000)
            (root / "tests" / "TestBig.cpp").write_text('TEST_CASE("a") {}\n  TEST_CASE("b") {}\n')
            metrics = trend.code_metrics(root)
        self.assertEqual(metrics["source_lines"], 2501)
        self.assertEqual(metrics["test_cases"], 2)
        self.assertEqual(metrics["largest_file"], "engine/render/src/Big.cpp")
        self.assertEqual(metrics["files_over_2000_lines"], 1)
        self.assertEqual(metrics["function_size_exemptions"], 1)
        self.assertEqual(metrics["tests_per_1000_lines"], 0.8)

    def test_hotspots_rank_changes_times_size(self) -> None:
        changes = {"a.cpp": 10, "b.cpp": 2, "gone.cpp": 50}
        lines = {"a.cpp": 500, "b.cpp": 4000}
        ranked = trend.rank_hotspots(changes, lines, top=5)
        self.assertEqual([h["file"] for h in ranked], ["b.cpp", "a.cpp"])
        self.assertEqual(ranked[0]["score"], 8)
        self.assertEqual(len(trend.rank_hotspots(changes, lines, top=1)), 1)

    def test_markdown_lists_regressions(self) -> None:
        period = trend.Period(datetime.date(2026, 12, 1), pull_numbers=[7])
        period.regressions = [(12, 7)]
        text = trend.build_markdown([period], "week")
        self.assertIn("| 2026-12-01 | 1 |", text)
        self.assertIn("#7 (opened in the period of 2026-12-01) fixed by #12", text)


if __name__ == "__main__":
    unittest.main()
