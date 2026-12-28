"""CI only (nightly): mutation testing of the lines changed since a base commit.

cargo-mutants puts small faults (a function that returns its default, `<` for `<=`, ...) into the changed lines, one at
a time, and runs the tests of that crate. A fault that no test notices marks behavior that nothing checks. Fails when
the tests notice fewer than MIN_SCORE_PERCENT of the faults.

A day's changes can hold more faults than fit in the job's time: they are tried in random order, and after
TIME_BUDGET_MIN the score counts those that were tried.

engine/rhi, engine/render and tools/editor are left out: their tests draw on the CPU and take minutes for each fault.

usage: python3 scripts/ci/mutation_changed_lines.py <base commit>
"""

import json
import os
import signal
import subprocess
import sys
import tempfile
from pathlib import Path

MIN_SCORE_PERCENT = 60
TIME_BUDGET_MIN = 80
NOT_MUTATED = ("engine/rhi/**", "engine/render/**", "tools/editor/**")
# cargo-mutants: 2 = a fault that no test noticed, 3 = a test that ran too long, which counts as noticed.
FINISHED = (0, 2, 3)


def read_outcomes(mutants_directory: Path) -> tuple[int, list[dict]]:
    """How many faults the tests noticed, and the faults that they did not."""
    outcomes = json.loads((mutants_directory / "outcomes.json").read_text(encoding="utf-8"))["outcomes"]
    faults = [(entry["scenario"]["Mutant"], entry["summary"]) for entry in outcomes if entry["scenario"] != "Baseline"]
    noticed = sum(summary in ("CaughtMutant", "Timeout") for _, summary in faults)
    return noticed, [mutant for mutant, summary in faults if summary == "MissedMutant"]


def report(noticed: int, missed: list[dict]) -> int:
    tried = noticed + len(missed)
    if not tried:
        print("No changed line can take a fault.")
        return 0
    for mutant in missed:
        line = mutant["span"]["start"]["line"]
        print(f"::warning file={mutant['file']},line={line}::No test notices this fault: {mutant['name']}")
    percent = 100 * noticed / tried
    print(f"The tests notice {noticed} of {tried} faults in the changed lines ({percent:.0f}%).")
    if percent < MIN_SCORE_PERCENT:
        print(f"::error::The tests notice less than {MIN_SCORE_PERCENT}% of the faults in the changed lines.")
        return 1
    return 0


def main() -> int:
    diff = subprocess.run(["git", "diff", f"{sys.argv[1]}..HEAD", "--", "*.rs"], stdout=subprocess.PIPE, check=True)
    if not diff.stdout.strip():
        print("No Rust line changed.")
        return 0
    with tempfile.TemporaryDirectory() as folder:
        diff_file = Path(folder) / "changed.diff"
        diff_file.write_bytes(diff.stdout)
        command = ["cargo", "mutants", "--workspace", "--in-place", "--shuffle", "--in-diff", str(diff_file)]
        # The multiplier is of the tests of all changed crates together; a fault runs those of one.
        command += ["--output", folder, "--timeout-multiplier", "2"]
        for pattern in NOT_MUTATED:
            command += ["--exclude", pattern]
        # A group of its own, so that the time limit also ends the build or test that runs.
        process = subprocess.Popen([*command, "--", "--locked"], start_new_session=True)
        try:
            code = process.wait(TIME_BUDGET_MIN * 60)
        except subprocess.TimeoutExpired:
            print(f"Stopped after {TIME_BUDGET_MIN} minutes; the score counts the faults tried so far.")
            os.killpg(process.pid, signal.SIGINT)
            process.wait()
            code = 0
        if code not in FINISHED:
            return code
        mutants_directory = Path(folder) / "mutants.out"
        if not (mutants_directory / "outcomes.json").is_file():
            return report(0, [])
        return report(*read_outcomes(mutants_directory))


if __name__ == "__main__":
    sys.exit(main())
