#!/usr/bin/env python3
"""Whole-engine line coverage from the lcov reports of the test jobs, in total and per module. It always exits 0.

    python3 scripts/ci/coverage_summary.py REPORT... [--merged FILE] [--summary FILE] [--json FILE]

scripts/ci/coverage.sh calls it. A line counts as covered when one of the jobs ran it; --merged writes such a report.
A module is the first two parts of a file's path: engine/world, tools/editor, samples/third_person_sample. Prints one
line with the total; --summary appends that line and the per-module table as Markdown (CI: $GITHUB_STEP_SUMMARY);
--json writes the numbers for other tools (the daily quality report reads the `engine-coverage` artifact of the
nightly run). No threshold: these are numbers to watch, the changed-line check is the gate.
"""

import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LineCounts = dict[str, dict[int, int]]  # how often each line of a file ran


def module_of(file_name: str) -> str:
    parts = Path(file_name).as_posix().split("/")
    return "/".join(parts[:2]) if len(parts) > 2 else parts[0]


def percent(covered: int, total: int) -> float:
    return round(100.0 * covered / total, 1) if total else 0.0


def merge_reports(reports: list[str], root: Path = ROOT) -> LineCounts:
    files: LineCounts = {}
    for report in reports:
        lines: dict[int, int] = {}
        for record in report.splitlines():
            kind, _, value = record.partition(":")
            if kind == "SF":
                lines = files.setdefault(Path(value).relative_to(root).as_posix(), {})
            elif kind == "DA":
                number, count = map(int, value.split(",")[:2])
                lines[number] = lines.get(number, 0) + count
    return files


def lcov(files: LineCounts) -> str:
    records = []
    for name, lines in sorted(files.items()):
        records += [f"SF:{name}", *(f"DA:{number},{count}" for number, count in sorted(lines.items())), "end_of_record"]
    return "\n".join(records) + "\n"


def summarize(files: LineCounts) -> dict:
    modules: dict[str, list[int]] = {}
    for name, lines in files.items():
        counts = modules.setdefault(module_of(name), [0, 0])
        counts[0] += sum(count > 0 for count in lines.values())
        counts[1] += len(lines)
    covered = sum(counts[0] for counts in modules.values())
    total = sum(counts[1] for counts in modules.values())
    return {
        "line_covered": covered,
        "line_total": total,
        "line_percent": percent(covered, total),
        "modules": [
            {"module": name, "line_covered": c, "line_total": t, "line_percent": percent(c, t)}
            for name, (c, t) in sorted(modules.items())
        ],
    }


def total_line(result: dict) -> str:
    return (
        f"Engine line coverage: {result['line_percent']}% "
        f"({result['line_covered']} of {result['line_total']} lines in engine/, tools/, samples/)"
    )


def markdown(result: dict) -> str:
    rows = [
        "## Engine coverage (report only)",
        "",
        total_line(result),
        "",
        "| Module | Lines covered | Lines | % |",
        "| --- | ---: | ---: | ---: |",
    ]
    rows += [
        f"| {m['module']} | {m['line_covered']} | {m['line_total']} | {m['line_percent']} |" for m in result["modules"]
    ]
    return "\n".join(rows) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("reports", type=Path, nargs="+")
    parser.add_argument("--merged", type=Path, help="write one lcov report of all here")
    parser.add_argument("--summary", type=Path, help="append the Markdown report here")
    parser.add_argument("--json", type=Path, help="write the numbers here")
    args = parser.parse_args()

    files = merge_reports([report.read_text(encoding="utf-8") for report in args.reports])
    result = summarize(files)
    print(total_line(result))
    if args.merged:
        args.merged.write_text(lcov(files), encoding="utf-8")
    if args.summary:
        with args.summary.open("a", encoding="utf-8") as summary:
            summary.write(markdown(result))
    if args.json:
        args.json.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
