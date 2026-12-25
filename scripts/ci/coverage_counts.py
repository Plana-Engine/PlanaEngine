#!/usr/bin/env python3
"""CI only: the line counts of the tests that ran in a build directory, as one gcovr JSON file (scripts/ci/coverage.sh).

gcovr reads one object after the other, so this runs one gcovr per core, each on its part of the objects, and adds the
parts up. Only line coverage is reported: the branches, calls and functions of each line, most of the file, are left out.

Usage: coverage_counts.py <build dir> <counts file> <gcovr option>...
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def object_files(build_directory: Path) -> list[Path]:
    """The counts of every object that ran, and the notes of the others: their lines did not run."""
    counts = sorted(build_directory.rglob("*.gcda"))
    names = {path.stem for path in counts}
    return counts + [path for path in sorted(build_directory.rglob("*.gcno")) if path.stem not in names]


def keep_line_counts(report: dict) -> dict:
    for file in report["files"]:
        file["functions"] = []
        for line in file["lines"]:
            line["branches"] = []
            line.pop("calls", None)
    return report


def main() -> int:
    build_directory, counts_file, *options = sys.argv[1:]
    files = object_files(Path(build_directory))
    if not files:
        print(f"no coverage data in {build_directory}", file=sys.stderr)
        return 1
    # Interleaved, so that the large objects of one directory do not all end up in the same part.
    parts = [part for part in (files[i :: os.cpu_count()] for i in range(os.cpu_count())) if part]
    with tempfile.TemporaryDirectory() as temporary:
        reports = [Path(temporary) / f"{i}.json" for i in range(len(parts))]

        def count(part: list[Path], report: Path) -> None:
            subprocess.run(["gcovr", *options, "--json", str(report), *map(str, part)], check=True)
            report.write_text(json.dumps(keep_line_counts(json.loads(report.read_text()))))

        with ThreadPoolExecutor(len(parts)) as pool:
            list(pool.map(count, parts, reports))
        added = [f"--add-tracefile={report}" for report in reports]
        subprocess.run(["gcovr", "--root", ".", "--merge-lines", *added, "--json", counts_file], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
