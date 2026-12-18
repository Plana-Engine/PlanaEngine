#!/usr/bin/env python3
"""Test for scripts/ci/failure_summary.py (CTest `plana_failure_summary_test`): the causes it names in hand-made job
logs shaped like the CI's (timestamps, Windows and Linux checkout paths), and the summary and annotations it prints.
Standard library only.
"""

import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
SCRIPT = REPO_ROOT / "scripts" / "ci" / "failure_summary.py"
sys.path.insert(0, str(SCRIPT.parent))
import failure_summary as summary  # noqa: E402

STAMP = "2026-12-18T09:29:56.2152993Z "

CLANG_TIDY_LOG = "\n".join(
    STAMP + line
    for line in [
        "FAILED: [code=1] engine/ui/CMakeFiles/plana_ui.dir/src/UiBind.cpp.o ",
        "/home/runner/work/PlanaEngine/PlanaEngine/engine/ui/src/UiBind.cpp:650:9: error: use 'std::println' instead"
        " of 'fprintf' [modernize-use-std-print,-warnings-as-errors]",
        "D:\\a\\PlanaEngine\\PlanaEngine\\tools\\editor\\src\\Shortcuts.cpp(97,9): error C2065: 'Value': undeclared"
        " identifier",
        "/home/runner/work/PlanaEngine/PlanaEngine/engine/ui/src/UiBind.cpp:650:9: error: use 'std::println' instead"
        " of 'fprintf' [modernize-use-std-print,-warnings-as-errors]",
        "##[error]Process completed with exit code 1.",
    ]
)

RULE = "-" * 79
TEST_LOG = "\n".join(
    STAMP + line
    for line in [
        RULE,
        "A kinematic door gives no triangles, closed or open, so its doorway stays",
        "walkable",
        RULE,
        "/home/runner/work/PlanaEngine/PlanaEngine/tests/ai/TestNavigationMeshFromPhysics.cpp:70",
        "." * 79,
        "",
        "/home/runner/work/PlanaEngine/PlanaEngine/tests/ai/TestNavigationMeshFromPhysics.cpp:103: FAILED:",
        "  CHECK( Path.size() == 2 )",
        "with expansion:",
        "  3 == 2",
        "",
        "=" * 79,
        "SUMMARY: ThreadSanitizer: data race in plana::core::JobSystem::Dispatch()",
        "The following tests FAILED:",
        "\t102 - A kinematic door gives no triangles, closed or open, so its doorway stays walkable (Failed) ai"
        " navmesh",
        "\t216 - A 1000-frame replay (0.0 error) (Timeout)",
        "Errors while running CTest",
        "##[error]Process completed with exit code 8.",
    ]
)

COVERAGE_LOG = "\n".join(
    STAMP + line
    for line in [
        "Failure. Coverage is below 80%.",
        "engine/rhi/src/DeviceSwapchain.cpp (0.0%): Missing lines 15-18,128",
        "engine/ui/src/UiBind.cpp (100%)",
        "Coverage: 64%",
        "error: tests run less than 80% of the changed engine/tools/games lines (list above).",
        "##[error]Process completed with exit code 1.",
    ]
)

INFRASTRUCTURE_LOG = "\n".join(
    STAMP + line
    for line in ["E: Unable to locate package ninja-build", "##[error]Process completed with exit code 100."]
)

UNKNOWN_LOG = "\n".join(
    STAMP + line for line in ["configuring", "::warning::something odd", "##[error]Process completed with exit code 3."]
)


class Causes(unittest.TestCase):
    def test_compiler_and_clang_tidy_errors_name_the_file_in_the_repository_once(self) -> None:
        causes, failed_tests, fallback = summary.summarize(CLANG_TIDY_LOG)
        self.assertEqual(
            [(cause["path"], cause["line"]) for cause in causes],
            [("engine/ui/src/UiBind.cpp", "650"), ("tools/editor/src/Shortcuts.cpp", "97")],
        )
        self.assertIn("[modernize-use-std-print", causes[0]["message"])
        self.assertIn("C2065: 'Value': undeclared identifier", causes[1]["message"])
        self.assertEqual((failed_tests, fallback), ([], []))

    def test_a_catch2_failure_names_its_test_and_expansion(self) -> None:
        causes, failed_tests, _ = summary.summarize(TEST_LOG)
        test = next(cause for cause in causes if cause["kind"] == "test")
        self.assertEqual((test["path"], test["line"]), ("tests/ai/TestNavigationMeshFromPhysics.cpp", "103"))
        self.assertIn(
            "'A kinematic door gives no triangles, closed or open, so its doorway stays walkable'", test["message"]
        )
        self.assertIn("CHECK( Path.size() == 2 ) with expansion: 3 == 2", test["message"])
        self.assertIn("ThreadSanitizer: data race", next(c for c in causes if c["kind"] == "sanitizer")["message"])
        self.assertEqual(
            failed_tests,
            [
                "A kinematic door gives no triangles, closed or open, so its doorway stays walkable (Failed)",
                "A 1000-frame replay (0.0 error) (Timeout)",
            ],
        )

    def test_the_coverage_gate_lists_the_missing_lines(self) -> None:
        causes, _, _ = summary.summarize(COVERAGE_LOG)
        self.assertEqual(causes[0]["message"], "changed-line coverage 64%, below the minimum")
        self.assertEqual((causes[1]["path"], causes[1]["line"]), ("engine/rhi/src/DeviceSwapchain.cpp", "15"))
        self.assertIn("lines 15-18,128", causes[1]["message"])
        self.assertEqual(len(causes), 2)

    def test_a_runner_failure_is_marked_as_infrastructure(self) -> None:
        causes, _, _ = summary.summarize(INFRASTRUCTURE_LOG)
        self.assertEqual([cause["kind"] for cause in causes], ["infrastructure"])
        self.assertIn("re-run the failed jobs once", summary.markdown("job", "", causes, [], []))

    def test_an_unknown_failure_quotes_the_lines_before_the_error(self) -> None:
        causes, failed_tests, fallback = summary.summarize(UNKNOWN_LOG)
        self.assertEqual((causes, failed_tests), ([], []))
        self.assertEqual(fallback, ["configuring", "::warning::something odd"])


class Output(unittest.TestCase):
    def test_annotations_escape_their_text_and_stop_at_the_limit(self) -> None:
        causes = [
            summary.make_cause("error", f"a.cpp:{line}: 100% wrong, really", "a.cpp", str(line)) for line in range(15)
        ]
        commands = summary.annotations("Linux (headless-debug) build", causes, [], [])
        self.assertEqual(len(commands), summary.MAXIMUM_ANNOTATIONS)
        self.assertEqual(
            commands[0],
            "::error file=a.cpp,line=0,title=Linux (headless-debug) build::error: a.cpp:0: 100%25 wrong, really",
        )
        self.assertEqual(
            summary.annotations("job%2", [], ["A test (Failed)"], []),
            ["::error title=job%252::failed tests: A test (Failed)"],
        )

    def test_the_script_prints_the_summary_without_running_quoted_commands(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            log = pathlib.Path(directory) / "job.log"
            log.write_text(UNKNOWN_LOG, encoding="utf-8")
            job_summary = pathlib.Path(directory) / "summary.md"
            environment = dict(os.environ, GITHUB_STEP_SUMMARY=str(job_summary))
            result = subprocess.run(
                [
                    sys.executable,
                    "-B",
                    str(SCRIPT),
                    str(log),
                    "Windows (windows-debug) build",
                    "https://example.invalid/1",
                ],
                capture_output=True,
                text=True,
                env=environment,
                check=True,
            )
            lines = result.stdout.splitlines()
            stop = lines[0]
            self.assertTrue(stop.startswith("::stop-commands::"))
            self.assertIn("::" + stop.split("::")[2] + "::", lines)
            self.assertIn("  ::warning::something odd", lines)
            self.assertEqual(lines[-1], "::error title=Windows (windows-debug) build::::warning::something odd")
            self.assertIn(
                "### [Windows (windows-debug) build](https://example.invalid/1) failed", job_summary.read_text()
            )


if __name__ == "__main__":
    unittest.main()
