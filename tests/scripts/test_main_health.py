#!/usr/bin/env python3
"""Test for scripts/ci/main_health.py: what a finished CI run of main leads to, with
GitHub replaced by hand-made answers. No network needed. Standard library only.
"""

import json
import pathlib
import sys
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import main_health  # noqa: E402

LOG = """2026-12-24T01:00:00Z test jump::a_long_jump_lands ... ok
2026-12-24T01:00:00Z test jump::a_short_jump_lands ... FAILED
2026-12-24T01:00:00Z failures:
2026-12-24T01:00:00Z     jump::a_short_jump_lands
2026-12-24T01:00:00Z FAIL: test_rows (test_quality_trend.Periods.test_rows)
"""


def run(conclusion: str, attempt: int = 1) -> dict:
    return {"id": 7, "conclusion": conclusion, "run_attempt": attempt, "head_sha": "new", "html_url": "https://run"}


class MainHealthTest(unittest.TestCase):
    def report(
        self, finished: dict, issue: dict | None = None, changed=("engine/a.rs",), released=("installer",)
    ) -> list[tuple]:
        """Every call that changes something on GitHub."""
        answers = {
            "issues?": [] if issue is None else [issue],
            "actions/runs/7/jobs": {
                "jobs": [
                    {
                        "id": 1,
                        "name": "Linux",
                        "html_url": "https://job",
                        "conclusion": "failure",
                        "steps": [{"name": "Test", "conclusion": "failure"}],
                    },
                    {"id": 2, "name": "CI", "html_url": "https://ci", "conclusion": "failure", "steps": []},
                ]
            },
            "actions/workflows": {"workflow_runs": [{"head_sha": "old"}]},
            "compare/old...new": {
                "commits": [{"commit": {"message": m}} for m in ("Faster jumps (#41)\n\nMore.", "New maze (#42)")]
            },
            "compare/released...new": {"files": [{"filename": name} for name in changed]},
        }
        changes = []

        def api(path: str, *arguments: str):
            if arguments:
                changes.append((path, *arguments))
                return None
            return next(answer for start, answer in answers.items() if path.startswith(start))

        def gh(*arguments: str) -> str:
            if arguments[0] == "workflow":
                changes.append(arguments)
            if arguments[0] == "release":
                return json.dumps({"version": "0.1.60", "commit": "released", **dict.fromkeys(released, {})})
            return LOG

        with (
            mock.patch.object(main_health, "api", api),
            mock.patch.object(main_health, "gh", gh),
            mock.patch.dict("os.environ", GH_REPO="owner/repository"),
        ):
            main_health.report(finished)
        return changes

    def test_a_first_failure_runs_the_failed_jobs_once_more(self):
        self.assertEqual(self.report(run("failure")), [("actions/runs/7/rerun-failed-jobs", "-X", "POST")])

    def test_a_second_failure_names_the_tests_and_the_pull_requests(self):
        [(path, *arguments)] = self.report(run("failure", attempt=2))
        self.assertEqual(path, "issues")
        body = arguments[-1]
        self.assertIn(
            "- [Linux](https://job): Test\n  - jump::a_short_jump_lands\n  - test_quality_trend.Periods.test_rows", body
        )
        self.assertIn("- Faster jumps (#41)\n- New maze (#42)\n", body)
        self.assertNotIn("[CI]", body)

    def test_an_issue_that_is_open_is_not_opened_again(self):
        issue = {"title": main_health.TITLE, "number": 3}
        self.assertEqual(self.report(run("failure", attempt=2), issue), [])

    def test_a_run_that_passes_closes_the_issue_and_releases_its_commit(self):
        closed, release = self.report(run("success"), {"title": main_health.TITLE, "number": 3})
        self.assertEqual(closed[0], "issues/3")
        self.assertEqual(release, ("workflow", "run", "release.yml", "--ref", "main", "-f", "commit=new"))

    def test_a_person_starts_the_first_release_in_rust(self):
        self.assertEqual(self.report(run("success"), released=()), [])

    def test_nothing_is_released_when_people_receive_no_change(self):
        changed = (
            "docs/ROADMAP.md",
            "tests/repository/a.rs",
            ".github/workflows/ci.yml",
            "scripts/ci/a.py",
            "samples/a/README.md",
        )
        self.assertEqual(self.report(run("success"), changed=changed), [])

    def test_markdown_of_the_program_is_tested_and_released(self):
        ci = (REPO_ROOT / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
        self.assertIn(f"grep -qvP '{main_health.DOCUMENT.pattern}'", ci)
        for path in ("engine/content/editor/ui/help_en.md", "tools/cli/src/new_game/AGENTS.md"):
            self.assertTrue((REPO_ROOT / path).is_file(), path)
            self.assertTrue(main_health.people_receive(path), path)
        for path in ("AGENTS.md", "docs/content/a.png", "samples/a/README.md"):
            self.assertFalse(main_health.people_receive(path), path)

    def test_a_commit_counts_as_passed_only_with_a_run_that_passed(self):
        for runs, expected in (([], False), ([run("success")], True)):
            with mock.patch.object(main_health, "api", return_value={"workflow_runs": runs}):
                self.assertEqual(main_health.passed("new"), expected)

    def test_a_cancelled_run_changes_nothing(self):
        self.assertEqual(self.report(run("cancelled")), [])


if __name__ == "__main__":
    unittest.main()
