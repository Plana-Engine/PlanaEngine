#!/usr/bin/env python3
"""CI only: the line counts of the tests that ran in a build directory, as one gcovr JSON file (scripts/ci/coverage.sh).

gcovr reads one object after the other, so this runs one gcovr per core, each on a part of the objects, and adds the
parts up. Only line coverage is reported, so the branches, calls and functions, most of the file, are left out.

With a base commit only the objects that hold code of a changed file are read: the changed-line check needs no others.

Usage: coverage_counts.py <build dir> <counts file> <base commit or ''> <gcovr option>...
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


def changed_file_names(base: str) -> list[bytes]:
    command = ["git", "diff", "--name-only", "--no-renames", "-z", f"{base}...HEAD", "--", "engine", "tools", "games"]
    paths = subprocess.run(command, check=True, capture_output=True).stdout.split(b"\0")
    return sorted({path.rsplit(b"/", 1)[-1] for path in paths if path})


def holds_code_of(object_file: Path, names: list[bytes]) -> bool:
    """The notes name every source file and header whose code the object holds."""
    notes = object_file.with_suffix(".gcno").read_bytes()
    return any(name in notes for name in names)


def keep_line_counts(report: dict) -> dict:
    for file in report["files"]:
        file["functions"] = []
        for line in file["lines"]:
            line["branches"] = []
            line.pop("calls", None)
    return report


def main() -> int:
    build_directory, counts_file, base, *options = sys.argv[1:]
    files = object_files(Path(build_directory))
    if not files:
        print(f"no coverage data in {build_directory}", file=sys.stderr)
        return 1
    if base:
        names = changed_file_names(base)
        everything = len(files)
        # At least one, so that there always is a report to add up.
        files = [file for file in files if holds_code_of(file, names)] or files[:1]
        print(f"{len(files)} of {everything} objects hold code of the changed files.")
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
