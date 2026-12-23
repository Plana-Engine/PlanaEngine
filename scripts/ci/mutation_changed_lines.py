"""Mutation testing of the lines changed since a base commit (CI only, nightly Linux `Mutation (changed lines)` job).

Mull plants small faults (mutants: `<` -> `<=`, `+` -> `-`, a removed call, ...) in the engine, tools and games
lines the pull request changes, then runs the tests that cover those files once per mutant. A mutant the tests do
not notice ("survived") marks a changed line whose behavior no test checks. The job fails when fewer than
MIN_SCORE_PERCENT of the reached mutants are noticed; survivors show as annotations on the pull request.

The rendering modules (engine/rhi, engine/render) and Editor are left out: their tests need the software GPU and
take minutes per run, once per mutant. GPU tests skip here (no Vulkan driver is visible to the test run).

Every test run here (the coverage run and Mull's runs) starts each selected test case in its own process through
scripts/ci/run_test_cases_separately.py, as CTest does in the other jobs. One process for all of them made a test
that leaves global state behind (a logger level) fail a later test case here only, so Mull stopped at its baseline
run ("Original test failed") on tests that pass in CI.

    python3 scripts/ci/mutation_changed_lines.py plan <base commit>
        Writes `mutate=true|false` to $GITHUB_OUTPUT: false when the change has no mutable C++ lines.
    python3 scripts/ci/mutation_changed_lines.py run <build dir> <base commit>
        Writes mull.yml, configures and builds the headless-mutation preset, runs mull-runner.
"""

from __future__ import annotations

import dataclasses
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True  # importing a sibling script must leave no __pycache__

import run_test_cases_separately  # noqa: E402

MIN_SCORE_PERCENT = 60
MIN_TIMEOUT_SEC = 30.0
TIMEOUT_FACTOR = 3.0
MUTATED_ROOTS = ("engine/", "tools/", "games/")
NOT_MUTATED_ROOTS = ("engine/rhi/", "engine/render/", "tools/editor/")
CPP_SUFFIXES = (".cpp", ".h")
REPOSITORY_ROOT = Path(__file__).resolve().parents[2]
SEPARATE_RUNNER = REPOSITORY_ROOT / "scripts" / "ci" / "run_test_cases_separately.py"
TESTS_DIRECTORY = REPOSITORY_ROOT / "tests"


def changed_files(base: str) -> list[str]:
    names = subprocess.run(
        ["git", "diff", "--name-only", "--diff-filter=AM", base, "HEAD"],
        cwd=REPOSITORY_ROOT,
        check=True,
        capture_output=True,
        text=True,
    ).stdout.split()
    return sorted(
        name
        for name in names
        if name.startswith(MUTATED_ROOTS) and not name.startswith(NOT_MUTATED_ROOTS) and name.endswith(CPP_SUFFIXES)
    )


def include_prefix(path: str) -> str:
    """The `#include "plana/..."` prefix of the module a file belongs to."""
    parts = path.split("/")
    if parts[0] == "games":
        return f"plana/games/{parts[1]}/"
    return f"plana/{parts[1]}/"


def select_test_files(files: list[str]) -> list[str]:
    """Test files that include a header named like a changed file; else every test file of the changed modules."""
    test_texts = {path.stem: path.read_text(encoding="utf-8") for path in sorted(TESTS_DIRECTORY.rglob("Test*.cpp"))}
    selected: set[str] = set()
    for file in files:
        header_name = f'/{Path(file).stem}.h"'
        by_header = {stem for stem, text in test_texts.items() if header_name in text}
        if not by_header:
            module_include = f'#include "{include_prefix(file)}'
            by_header = {stem for stem, text in test_texts.items() if module_include in text}
        selected |= by_header
    return sorted(selected)


def write_output(key: str, value: str) -> None:
    output = os.environ.get("GITHUB_OUTPUT")
    if output:
        with open(output, "a", encoding="utf-8") as stream:
            stream.write(f"{key}={value}\n")
    print(f"{key}={value}")


def write_summary(text: str) -> None:
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8") as stream:
            stream.write(text + "\n")


def plan(base: str) -> int:
    files = changed_files(base)
    write_output("mutate", "true" if files else "false")
    if not files:
        write_summary("## Mutation testing\nNo changed C++ lines outside the rendering modules and Editor.")
    return 0


def write_mull_config(build_directory: Path, base: str, files: list[str]) -> Path:
    config = build_directory / "mull.yml"
    lines = [
        f"gitDiffRef: {base}",
        f"gitProjectRoot: {REPOSITORY_ROOT}",
        "includePaths:",
        *(f"  - '{re.escape(file)}$'" for file in files),
        "quiet: false",
    ]
    build_directory.mkdir(parents=True, exist_ok=True)
    config.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return config


@dataclasses.dataclass
class MutationBuild:
    """The instrumented test program and how the selected tests are run with it."""

    directory: Path
    environment: dict[str, str]
    test_filter: str

    @property
    def test_program(self) -> Path:
        return self.directory / "bin" / "plana_tests"

    @property
    def test_arguments(self) -> list[str]:
        return [str(self.test_program), self.test_filter, "--filenames-as-tags"]

    def execute(
        self, command: list[str], extra_environment: dict[str, str] | None = None
    ) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            command,
            cwd=self.directory / "tests",
            env={**self.environment, **(extra_environment or {})},
            capture_output=True,
            text=True,
            check=False,
        )

    def run_tests(self, extra_environment: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
        return self.execute([sys.executable, str(SEPARATE_RUNNER), *self.test_arguments], extra_environment)


def build_mutated_tests(build_directory: Path, base: str, files: list[str], test_files: list[str]) -> MutationBuild:
    environment = dict(os.environ)
    environment["MULL_CONFIG"] = str(write_mull_config(build_directory, base, files))
    for command in (
        ["cmake", "--preset", "headless-mutation"],
        ["cmake", "--build", "--preset", "headless-mutation", "--target", "plana_tests"],
    ):
        subprocess.run(command, cwd=REPOSITORY_ROOT, env=environment, check=True)
    # No Vulkan driver: GPU tests skip instead of running on the software rasterizer once per mutant.
    environment["VK_DRIVER_FILES"] = "/nonexistent/no_vulkan_driver.json"
    environment.pop("PLANA_REQUIRE_GPU", None)
    test_filter = ",".join(f"[#{stem}]~[perf]" for stem in test_files)
    return MutationBuild(build_directory, environment, test_filter)


def print_backtrace(build: MutationBuild, test_name: str) -> None:
    test = run_test_cases_separately.exact_name_specification(test_name)
    subprocess.run(
        ["gdb", "-batch", "-ex", "run", "-ex", "bt 40", "--args", str(build.test_program), test],
        cwd=build.directory / "tests",
        env=build.environment,
        check=False,
    )


def measure_coverage(build: MutationBuild) -> tuple[Path, float] | None:
    """Runs the tests without any mutant. Returns the merged profile and the run's seconds, or None if a test failed."""
    profile_directory = build.directory / "mull-profiles"
    shutil.rmtree(profile_directory, ignore_errors=True)
    profile_directory.mkdir(parents=True)
    started = time.monotonic()
    tests = build.run_tests({"LLVM_PROFILE_FILE": str(profile_directory / "%p.profraw")})
    duration_sec = time.monotonic() - started
    print(f"Coverage run of the selected tests ({duration_sec:.1f} s):", *tests.stdout.splitlines()[-3:], sep="\n  ")
    if tests.returncode != 0:
        print(tests.stdout, tests.stderr, sep="\n", file=sys.stderr)
        failed_names = [
            line.removeprefix("failed: ") for line in tests.stdout.splitlines() if line.startswith("failed: ")
        ]
        if failed_names and shutil.which("gdb"):
            print_backtrace(build, failed_names[0])
        print("error: the selected tests fail before any mutant is planted", file=sys.stderr)
        return None
    profile_data = build.directory / "mull.profdata"
    profiles = [str(profile) for profile in sorted(profile_directory.glob("*.profraw"))]
    subprocess.run(["llvm-profdata-19", "merge", "-sparse", *profiles, "-o", str(profile_data)], check=True)
    return profile_data, duration_sec


def run_mutants(build: MutationBuild, profile_data: Path, timeout_sec: float) -> subprocess.CompletedProcess[str]:
    result = build.execute(
        [
            "mull-runner",
            *("--coverage-info", str(profile_data)),
            *("--reporters", "IDE", "--reporters", "GithubAnnotations"),
            *("--mutation-score-threshold", str(MIN_SCORE_PERCENT)),
            "--no-test-output",
            *("--timeout", str(int(timeout_sec * 1000))),
            *("--test-program", sys.executable),
            str(build.test_program),
            "--",
            str(SEPARATE_RUNNER),
            "--stop-at-first-failure",
            *("--case-timeout-sec", str(int(timeout_sec))),
            *build.test_arguments,
        ]
    )
    print(result.stdout)
    print(result.stderr, file=sys.stderr)
    return result


def explain_failure(build: MutationBuild, mutants_were_scored: bool) -> None:
    if mutants_were_scored:
        print(
            f"error: the tests notice fewer than {MIN_SCORE_PERCENT}% of the mutants on the changed lines. Each "
            "survivor above is a changed line whose behavior no test checks: add a test that fails when it changes.",
            file=sys.stderr,
        )
        return
    rerun = build.run_tests()
    print(rerun.stdout, rerun.stderr, sep="\n", file=sys.stderr)
    if rerun.returncode != 0:
        reason = "a test above failed again without any mutant after passing in the coverage run: it is flaky"
    else:
        reason = "the tests passed when run again: a test is flaky, or Mull's run timed out (see its output)"
    print(f"error: mull-runner stopped before scoring the mutants; {reason}", file=sys.stderr)


def run(build_directory: Path, base: str) -> int:
    files = changed_files(base)
    if not files:
        return plan(base)
    test_files = select_test_files(files)
    if not test_files:
        write_summary("## Mutation testing\nNo test file includes the changed modules; nothing to run.")
        print("error: no test file includes the changed modules", file=sys.stderr)
        return 1

    build = build_mutated_tests(build_directory, base, files, test_files)
    coverage = measure_coverage(build)
    if coverage is None:
        return 1
    profile_data, coverage_sec = coverage
    print("Mutated files:", *files, sep="\n  ")
    print("Test files:", *test_files, sep="\n  ")
    result = run_mutants(build, profile_data, max(MIN_TIMEOUT_SEC, TIMEOUT_FACTOR * coverage_sec))
    report = [line for line in result.stdout.splitlines() if not line.startswith("::")]
    write_summary(
        f"## Mutation testing (minimum score {MIN_SCORE_PERCENT}%)\n"
        f"Mutated: {', '.join(files)}\n\nTests: {', '.join(test_files)}\n\n```\n" + "\n".join(report[-80:]) + "\n```"
    )
    if result.returncode != 0:
        explain_failure(build, mutants_were_scored="Mutation score" in result.stdout)
    return result.returncode


def main() -> int:
    if len(sys.argv) == 3 and sys.argv[1] == "plan":
        return plan(sys.argv[2])
    if len(sys.argv) == 4 and sys.argv[1] == "run":
        return run(REPOSITORY_ROOT / sys.argv[2], sys.argv[3])
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
