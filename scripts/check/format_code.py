#!/usr/bin/env python3
"""Formats (or checks) the repository's tracked files. The one place that knows which formatter a file gets:

    C++                 clang-format, .clang-format
    JSON data files     scripts/check/format_json.py (canonical layout; content/, games/, tests/content/)
    Markdown            scripts/check/format_markdown.py (one sentence per line)
    Python              ruff format and ruff check (pyproject.toml), and scripts/check/check_python_names.py
                        (banned abbreviations: reported, never rewritten)

    python3 -B scripts/check/format_code.py            # rewrite files in place
    python3 -B scripts/check/format_code.py --check    # exit 1 if any file is not formatted (CI's Lint job)
    python3 -B scripts/check/format_code.py [--check] -- <files...>   # only the given files

scripts/check/format.sh and scripts/check/format.ps1 start it, and scripts/check/check_changed_files.py and
scripts/check/check_style.py import it. CLANG_FORMAT and RUFF name other binaries than the ones on PATH. CI pins
clang-format 22.1.3 and ruff 0.16.9. Standard library only.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import difflib
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True  # importing a sibling script must leave no __pycache__

import format_json  # noqa: E402

REPO_ROOT = Path(__file__).resolve().parents[2]
CLANG_FORMAT_VERSION = "22.1.3"
RUFF_VERSION = "0.16.9"
CPP_SUFFIXES = (".cpp", ".h", ".hpp", ".inl", ".cc")
DIFF_LINES_SHOWN = 40
FILES_PER_COMMAND = 200  # Windows limits the length of one command line.
HOW_TO_FIX = (
    "(AGENTS.md rule `mechanical-formatting`). Run scripts/check/format.sh (or scripts/check/format.ps1); "
    "never format by hand"
)


def clang_format_major(clang_format: str) -> str:
    """The major version of a clang-format, or "" when it does not run."""
    try:
        output = subprocess.run([clang_format, "--version"], capture_output=True, text=True, check=False).stdout
    except OSError:
        return ""
    match = re.search(r"version (\d+)", output)
    return match.group(1) if match else ""


def unformatted_cpp(files: list[str], clang_format: str, root: Path) -> list[str]:
    """The files clang-format would change."""

    def is_unformatted(file: str) -> bool:
        command = [clang_format, "--dry-run", "--Werror", file]
        return subprocess.run(command, cwd=root, capture_output=True, check=False).returncode != 0

    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        return [file for file, unformatted in zip(files, pool.map(is_unformatted, files), strict=True) if unformatted]


def print_cpp_change(file: str, clang_format: str) -> None:
    formatted = subprocess.run([clang_format, file], cwd=REPO_ROOT, capture_output=True, check=False).stdout
    difference = difflib.unified_diff(
        (REPO_ROOT / file).read_text(encoding="utf-8").splitlines(),
        formatted.decode("utf-8", errors="replace").splitlines(),
        file,
        f"{file} (formatted)",
        lineterm="",
    )
    for line in list(difference)[:DIFF_LINES_SHOWN]:
        print(line.encode("ascii", errors="backslashreplace").decode("ascii"))


def run(command: list[str], files: list[str]) -> bool:
    """Runs the command on the files, a part of them at a time. False when a run failed."""
    parts = [files[start : start + FILES_PER_COMMAND] for start in range(0, len(files), FILES_PER_COMMAND)]
    return all([subprocess.run([*command, *part], cwd=REPO_ROOT, check=False).returncode == 0 for part in parts])


def format_cpp(files: list[str], check: bool, clang_format: str) -> bool:
    if not check:
        return run([clang_format, "-i"], files)
    unformatted = unformatted_cpp(files, clang_format, REPO_ROOT)
    for file in unformatted:
        print(f"not clang-formatted: {file}")
        print_cpp_change(file, clang_format)
    return not unformatted


def format_with_script(script: str, files: list[str], check: bool) -> bool:
    options = ["--check"] if check else []
    return run([sys.executable, "-B", f"scripts/check/{script}", *options, "--"], files)


def format_python(files: list[str], check: bool, ruff: str) -> bool:
    formatted = run([ruff, "format", "--no-cache", *(["--check"] if check else [])], files)
    linted = run([ruff, "check", "--no-cache", *([] if check else ["--fix"])], files)
    names_spelled_out = run([sys.executable, "-B", "scripts/check/check_python_names.py", "--"], files)
    return formatted and linted and names_spelled_out


def format_files(files: list[str], check: bool, clang_format: str, ruff: str) -> bool:
    """Formats (or checks) each file with its formatter; other files are left out. False when a check or tool failed."""
    cpp_files = [file for file in files if file.endswith(CPP_SUFFIXES)]
    json_files = [file for file in files if format_json.is_formatted(file)]
    markdown_files = [file for file in files if file.endswith(".md")]
    python_files = [file for file in files if file.endswith(".py")]
    passed = True
    if json_files:
        passed = format_with_script("format_json.py", json_files, check) and passed
    if markdown_files:
        passed = format_with_script("format_markdown.py", markdown_files, check) and passed
    if python_files:
        passed = format_python(python_files, check, ruff) and passed
    if cpp_files:
        passed = format_cpp(cpp_files, check, clang_format) and passed
    counts = (
        f"{len(cpp_files)} C++, {len(json_files)} JSON data, {len(markdown_files)} Markdown, {len(python_files)} Python"
    )
    if passed:
        print(f"format_code: {counts} files OK")
    else:
        print(f"format_code: FAIL, files above are not formatted {HOW_TO_FIX}")
    return passed


def tracked_files() -> list[str]:
    listed = subprocess.run(["git", "ls-files", "-z"], cwd=REPO_ROOT, capture_output=True, check=True).stdout
    return [name for name in listed.decode("utf-8").split("\0") if name and (REPO_ROOT / name).is_file()]


def find_clang_format() -> str:
    major = CLANG_FORMAT_VERSION.split(".")[0]
    named = os.environ.get("CLANG_FORMAT")
    return named or shutil.which(f"clang-format-{major}") or shutil.which("clang-format") or "clang-format"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true", help="change nothing, exit 1 if a file is not formatted")
    parser.add_argument("files", nargs="*", help="only these files (after --); default: every tracked file")
    options = parser.parse_args()
    missing = [file for file in options.files if not (REPO_ROOT / file).is_file()]
    if missing:
        parser.error(f"no such file in the repository: {', '.join(missing)}")

    clang_format = find_clang_format()
    ruff = os.environ.get("RUFF") or "ruff"
    for tool, version in ((clang_format, CLANG_FORMAT_VERSION), (ruff, RUFF_VERSION)):
        if shutil.which(tool) is None:
            name = "ruff" if tool == ruff else "clang-format"
            print(f"error: {tool} not found (pip install {name}=={version})", file=sys.stderr)
            return 2
    major = clang_format_major(clang_format)
    if major != CLANG_FORMAT_VERSION.split(".")[0]:
        print(f"warning: {clang_format} is version {major}, CI uses {CLANG_FORMAT_VERSION}; output may differ")
    sys.stdout.reconfigure(line_buffering=True)  # keep this script's lines in order with the tools it starts
    return 0 if format_files(options.files or tracked_files(), options.check, clang_format, ruff) else 1


if __name__ == "__main__":
    sys.exit(main())
