#!/usr/bin/env python3
"""Whole-engine line coverage from the JSON summary of cargo-llvm-cov, in total and per module. It always exits 0.

    python3 scripts/ci/coverage_summary.py SUMMARY_JSON [--summary FILE] [--json FILE]

scripts/ci/coverage.sh calls it. A module is the first two parts of a file's path: engine/world,
tools/editor, games/third_person_sample. Prints one line with the total; --summary appends that line and the
per-module table as Markdown (CI: $GITHUB_STEP_SUMMARY); --json writes the numbers for other tools (the daily quality
report reads the `engine-coverage` artifact of the nightly run). No threshold: these are numbers to watch, the
changed-line check is the gate.
"""

import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def module_of(file_name: str) -> str:
    parts = Path(file_name).as_posix().split("/")
    return "/".join(parts[:2]) if len(parts) > 2 else parts[0]


def percent(covered: int, total: int) -> float:
    return round(100.0 * covered / total, 1) if total else 0.0


def summarize(llvm_summary: dict, root: Path = ROOT) -> dict:
    modules: dict[str, list[int]] = {}
    for entry in llvm_summary["data"][0]["files"]:
        counts = modules.setdefault(module_of(str(Path(entry["filename"]).relative_to(root))), [0, 0])
        counts[0] += entry["summary"]["lines"]["covered"]
        counts[1] += entry["summary"]["lines"]["count"]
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
        f"({result['line_covered']} of {result['line_total']} lines in engine/, tools/, games/)"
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
    parser.add_argument("llvm_summary", type=Path)
    parser.add_argument("--summary", type=Path, help="append the Markdown report here")
    parser.add_argument("--json", type=Path, help="write the numbers here")
    args = parser.parse_args()

    result = summarize(json.loads(args.llvm_summary.read_text(encoding="utf-8")))
    print(total_line(result))
    if args.summary:
        with args.summary.open("a", encoding="utf-8") as summary:
            summary.write(markdown(result))
    if args.json:
        args.json.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
