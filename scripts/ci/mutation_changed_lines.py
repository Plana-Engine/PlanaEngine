"""Mutation testing of the lines changed since a base commit (CI only, nightly Linux `Mutation (changed lines)` job).

Mull plants small faults (mutants: `<` -> `<=`, `+` -> `-`, a removed call, ...) in the changed engine, tools and games
lines. Each mutant is then switched on alone while the tests of its own source file run (select_test_files). A mutant
those tests do not notice ("survived") marks a changed line whose behavior they do not check; survivors show as
annotations on the run. The job fails when fewer than MIN_SCORE_PERCENT of the checked mutants are noticed.

A day's changes can hold more mutants than fit in the job's time, so the run stops by itself after TIME_BUDGET_MIN and
reports the score so far and the files it did not finish. It goes file by file (finding the mutants of one file alone
takes about a minute), the files with the shortest tests first.

The rendering modules (engine/rhi, engine/render) and Editor are left out: their tests need the software GPU and
take minutes per run, once per mutant. GPU tests skip here (no Vulkan driver is visible to the test run).

Every test case runs in its own process, as CTest does: a test that leaves global state behind (a logger level) cannot
make a later one fail or pass here only.

    python3 scripts/ci/mutation_changed_lines.py plan <base commit>
        Writes `mutate=true|false` to $GITHUB_OUTPUT: false when the change has no mutable C++ lines.
    python3 scripts/ci/mutation_changed_lines.py run <build dir> <base commit>
        Writes mull.yml, configures and builds the headless-mutation preset, runs the mutants.
"""

from __future__ import annotations

import collections
import concurrent.futures
import dataclasses
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True  # wsl_checks.sh imports this script: it must leave no __pycache__

MIN_SCORE_PERCENT = 60
# Counted from the start of `run`, build included (CI builds the vcpkg ports before it).
TIME_BUDGET_MIN = 80
# A mutant can make a test wait forever.
MIN_CASE_TIMEOUT_SEC = 30.0
CASE_TIMEOUT_FACTOR = 10.0
ALL_SKIPPED_EXIT_CODE = 4  # Catch2: every selected test case skipped itself
MUTATED_ROOTS = ("engine/", "tools/", "games/")
NOT_MUTATED_ROOTS = ("engine/rhi/", "engine/render/", "tools/editor/")
CPP_SUFFIXES = (".cpp", ".h")
REPOSITORY_ROOT = Path(__file__).resolve().parents[2]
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


def write_mull_config(config: Path, base: str, files: list[str]) -> Path:
    lines = [
        f"gitDiffRef: {base}",
        f"gitProjectRoot: {REPOSITORY_ROOT}",
        "includePaths:",
        *(f"  - '{re.escape(file)}$'" for file in files),
        "quiet: false",
    ]
    config.parent.mkdir(parents=True, exist_ok=True)
    config.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return config


@dataclasses.dataclass(frozen=True)
class Mutant:
    identifier: str  # the environment variable that switches it on
    file: str
    line: int
    mutator: str


@dataclasses.dataclass(frozen=True)
class CaseRun:
    passed: bool
    duration_sec: float
    output: str


class TestProgram:
    """plana_tests, run one test case per process."""

    def __init__(self, path: Path, working_directory: Path, environment: dict[str, str]) -> None:
        self.path = path
        self.working_directory = working_directory
        self.environment = environment

    def list_cases(self, test_file: str) -> list[str]:
        listing = subprocess.run(
            [str(self.path), "--filenames-as-tags", "--list-tests", "--verbosity", "quiet", f"[#{test_file}]~[perf]"],
            cwd=self.working_directory,
            env=self.environment,
            check=True,
            capture_output=True,
            text=True,
        )
        return [line for line in listing.stdout.splitlines() if line.strip()]

    def run_case(self, name: str, extra_environment: dict[str, str], timeout_sec: float | None) -> CaseRun:
        exact_name = re.sub(r'([\\"\[\],~*!])', r"\\\1", name)
        started = time.monotonic()
        # Not a pipe: a process the test left behind would hold it open after the timeout killed the test.
        with tempfile.TemporaryFile() as output:
            try:
                return_code = subprocess.run(
                    [str(self.path), "--warn", "UnmatchedTestSpec", exact_name],
                    cwd=self.working_directory,
                    env={**self.environment, **extra_environment},
                    check=False,
                    stdout=output,
                    stderr=subprocess.STDOUT,
                    timeout=timeout_sec,
                ).returncode
            except subprocess.TimeoutExpired:
                return CaseRun(False, time.monotonic() - started, f"timed out after {timeout_sec:.0f} s")
            output.seek(0)
            text = output.read().decode(errors="replace")
        return CaseRun(return_code in (0, ALL_SKIPPED_EXIT_CODE), time.monotonic() - started, text)


def find_reached_mutants(test_program: Path, config: Path, profile_data: Path) -> list[Mutant]:
    """The planted mutants of the config's files on lines the profile's tests ran (mull-runner lists, runs nothing)."""
    report = profile_data.with_suffix(".sqlite")
    report.unlink(missing_ok=True)
    command = ["mull-runner", "--dry-run", "--allow-surviving", "--coverage-info", str(profile_data)]
    # mull-runner always runs the test program once first; the coverage run already did that here.
    command += ["--test-program", shutil.which("true") or "/bin/true"]
    command += ["--reporters", "SQLite", "--report-dir", str(report.parent), "--report-name", report.stem]
    listing = subprocess.run(
        [*command, str(test_program)],
        env={**os.environ, "MULL_CONFIG": str(config)},
        check=False,
        capture_output=True,
        text=True,
    )
    if listing.returncode != 0:
        raise RuntimeError(f"mull-runner could not list the mutants:\n{listing.stdout}\n{listing.stderr}")
    if not report.exists():  # no mutants
        return []
    with sqlite3.connect(report) as database:
        rows = database.execute("SELECT mutant_id, filename, line_number, mutator FROM mutant").fetchall()
    return [
        Mutant(identifier, os.path.relpath(file, REPOSITORY_ROOT), line, mutator)
        for identifier, file, line, mutator in sorted(rows)
    ]


def merge_profiles(profiles: list[Path], output: Path) -> None:
    inputs = output.with_suffix(".txt")
    inputs.write_text("\n".join(map(str, profiles)) + "\n", encoding="utf-8")
    subprocess.run(["llvm-profdata-19", "merge", "-sparse", "-f", str(inputs), "-o", str(output)], check=True)


def is_noticed(
    tests: TestProgram, mutant: Mutant, cases: list[str], case_sec: dict[str, float], deadline: float
) -> bool | None:
    """Whether a test case fails with the mutant on; None when the deadline came first."""
    for name in cases:
        remaining_sec = deadline - time.monotonic()
        if remaining_sec <= 0:
            return None
        timeout_sec = max(MIN_CASE_TIMEOUT_SEC, CASE_TIMEOUT_FACTOR * case_sec[name])
        case_run = tests.run_case(name, {mutant.identifier: "1"}, min(timeout_sec, remaining_sec))
        if not case_run.passed:
            return True if time.monotonic() < deadline else None
    return False


def report(
    files: list[str], results: dict[Mutant, bool | None], unreached: list[Mutant], failed_cases: list[str]
) -> int:
    """Prints and summarizes the results (None: not checked in time); returns the job's exit code."""
    noticed = sum(result is True for result in results.values())
    survivors = [mutant for mutant, result in results.items() if result is False]
    unchecked = collections.Counter(mutant.file for mutant, result in results.items() if result is None)
    checked = noticed + len(survivors)
    lines = [f"{len(files)} changed files, {len(results)} mutants."]
    if checked > 0:
        lines.append(f"Score: {100 * noticed // checked}% ({noticed} of {checked} checked mutants noticed).")
    if unreached:
        lines.append(f"{len(unreached)} more mutants are on lines that only tests of other files run; not checked.")
    if survivors:
        lines += ["", "Survived (no test of that file fails):"]
        lines += [f"- {mutant.file}:{mutant.line} {mutant.mutator}" for mutant in survivors]
    if unchecked:
        lines += ["", f"Not checked within {TIME_BUDGET_MIN} minutes ({unchecked.total()} mutants):"]
        lines += [f"- {file}: {count}" for file, count in unchecked.most_common()]
    if failed_cases:
        lines += ["", "Left out, because they fail without any mutant:", *(f"- {name}" for name in failed_cases)]
    print(*lines, sep="\n")
    write_summary(f"## Mutation testing (minimum score {MIN_SCORE_PERCENT}%)\n" + "\n".join(lines))
    for mutant in survivors:
        print(f"::warning file={mutant.file},line={mutant.line}::Survived: {mutant.mutator}")

    if results and checked == 0:
        print("error: no mutant was checked in time", file=sys.stderr)
        return 1
    if 100 * noticed < MIN_SCORE_PERCENT * checked:
        print(
            f"error: the tests notice fewer than {MIN_SCORE_PERCENT}% of the checked mutants. Each survivor above is a "
            "changed line whose behavior no test of that file checks: add a test that fails when it changes.",
            file=sys.stderr,
        )
        return 1
    return 1 if failed_cases else 0


def run(build_directory: Path, base: str) -> int:
    deadline = time.monotonic() + TIME_BUDGET_MIN * 60
    files = changed_files(base)
    if not files:
        return plan(base)

    config = write_mull_config(build_directory / "mull.yml", base, files)
    environment = {**os.environ, "MULL_CONFIG": str(config)}
    subprocess.run(["cmake", "--preset", "headless-mutation"], cwd=REPOSITORY_ROOT, env=environment, check=True)
    subprocess.run(
        ["cmake", "--build", "--preset", "headless-mutation", "--target", "plana_tests"],
        cwd=REPOSITORY_ROOT,
        env=environment,
        check=True,
    )

    # No Vulkan driver: GPU tests skip instead of running on the software rasterizer once per mutant.
    environment["VK_DRIVER_FILES"] = "/nonexistent/no_vulkan_driver.json"
    environment["LLVM_PROFILE_FILE"] = "/dev/null"
    environment.pop("PLANA_REQUIRE_GPU", None)
    tests = TestProgram(build_directory / "bin" / "plana_tests", build_directory / "tests", environment)
    work_directory = build_directory / "mutation"
    shutil.rmtree(work_directory, ignore_errors=True)
    work_directory.mkdir(parents=True)

    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as workers:
        started = time.monotonic()
        test_files = select_test_files(files)
        cases = dict(zip(test_files, workers.map(tests.list_cases, test_files), strict=True))
        names = [(test_file, name) for test_file in test_files for name in cases[test_file]]

        def run_for_coverage(case: tuple[str, str]) -> CaseRun:
            profile = work_directory / case[0] / "%p.profraw"
            return tests.run_case(case[1], {"LLVM_PROFILE_FILE": str(profile)}, None)

        coverage_runs = dict(zip(names, workers.map(run_for_coverage, names), strict=True))
        case_sec = {name: case_run.duration_sec for (_, name), case_run in coverage_runs.items()}
        failed_cases = [name for (_, name), case_run in coverage_runs.items() if not case_run.passed]
        for (_, name), case_run in coverage_runs.items():
            if not case_run.passed:
                print(f"failed without any mutant: {name}", case_run.output, sep="\n", file=sys.stderr)
        print(f"Coverage run: {len(names)} test cases of {len(test_files)} test files in", end=" ")
        print(f"{time.monotonic() - started:.0f} s", flush=True)

        started = time.monotonic()
        all_profiles = work_directory / "all.profdata"
        merge_profiles(sorted(work_directory.glob("*/*.profraw")), all_profiles)
        all_mutants = find_reached_mutants(tests.path, config, all_profiles)
        mutated_files = sorted({mutant.file for mutant in all_mutants})
        print(f"Found {len(all_mutants)} mutants in {len(mutated_files)} files in", end=" ")
        print(f"{time.monotonic() - started:.0f} s", flush=True)

        test_files_of = {file: select_test_files([file]) for file in mutated_files}
        cases_of: dict[str, list[str]] = {}
        for file in mutated_files:
            own_cases = {name for test_file in test_files_of[file] for name in cases[test_file]} - set(failed_cases)
            cases_of[file] = sorted(own_cases, key=lambda name: case_sec[name])

        def find_mutants_of_file(file: str) -> list[Mutant]:
            profiles = [path for own in test_files_of[file] for path in (work_directory / own).glob("*.profraw")]
            if not profiles:
                return []
            stem = work_directory / file.replace("/", "__")
            merge_profiles(sorted(profiles), stem.with_name(stem.name + ".profdata"))
            file_config = write_mull_config(stem.with_name(stem.name + ".yml"), base, [file])
            return find_reached_mutants(tests.path, file_config, stem.with_name(stem.name + ".profdata"))

        def check_file(file: str) -> dict[Mutant, bool | None]:
            if time.monotonic() >= deadline:
                return {mutant: None for mutant in all_mutants if mutant.file == file}
            return {
                mutant: is_noticed(tests, mutant, cases_of[file], case_sec, deadline)
                for mutant in find_mutants_of_file(file)
            }

        started = time.monotonic()
        mutated_files.sort(key=lambda file: sum(case_sec[name] for name in cases_of[file]))
        results: dict[Mutant, bool | None] = {}
        for results_of_file in workers.map(check_file, mutated_files):
            results |= results_of_file
        print(f"Checked the files for {time.monotonic() - started:.0f} s")
    unreached = sorted(set(all_mutants) - set(results), key=lambda mutant: mutant.identifier)
    return report(files, results, unreached, failed_cases)


def main() -> int:
    if len(sys.argv) == 3 and sys.argv[1] == "plan":
        return plan(sys.argv[2])
    if len(sys.argv) == 4 and sys.argv[1] == "run":
        return run(REPOSITORY_ROOT / sys.argv[2], sys.argv[3])
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
