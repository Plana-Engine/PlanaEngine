#!/usr/bin/env python3
"""Formats (or checks) the repository's files, new ones too. The one place that knows which formatter a file gets:

    Rust                cargo fmt (always the whole workspace)
    Slang               scripts/check/check_slang.py (reported, never rewritten)
    JSON data files     scripts/check/format_json.py (canonical layout; engine/content/, samples/,
                        tools/playtest/content/)
    Markdown            scripts/check/format_markdown.py (one sentence per line)
    Python              ruff format and ruff check (pyproject.toml), and scripts/check/check_python_names.py
                        (banned abbreviations: reported, never rewritten)

    python3 -B scripts/check/format_code.py            # rewrite files in place
    python3 -B scripts/check/format_code.py --check    # exit 1 if any file is not formatted (CI's Lint job)
    python3 -B scripts/check/format_code.py [--check] -- <files...>   # only the given files

scripts/check/format.sh starts it. RUFF names another binary than the one on PATH. CI pins
ruff 0.16.9. Standard library only.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True  # importing a sibling script must leave no __pycache__

import format_json  # noqa: E402

REPO_ROOT = Path(__file__).resolve().parents[2]
RUFF_VERSION = "0.16.9"
FILES_PER_COMMAND = 200  # Windows limits the length of one command line.
HOW_TO_FIX = "Run python -B scripts/check/format_code.py; never format by hand"


def run(command: list[str], files: list[str]) -> bool:
    """Runs the command on the files, a part of them at a time. False when a run failed."""
    parts = [files[start : start + FILES_PER_COMMAND] for start in range(0, len(files), FILES_PER_COMMAND)]
    return all([subprocess.run([*command, *part], cwd=REPO_ROOT, check=False).returncode == 0 for part in parts])


def format_rust(check: bool) -> bool:
    command = ["cargo", "fmt", "--all", *(["--check"] if check else [])]
    return subprocess.run(command, cwd=REPO_ROOT, check=False).returncode == 0


def format_with_script(script: str, files: list[str], check: bool) -> bool:
    options = ["--check"] if check else []
    return run([sys.executable, "-B", f"scripts/check/{script}", *options, "--"], files)


def format_python(files: list[str], check: bool, ruff: str) -> bool:
    formatted = run([ruff, "format", "--no-cache", *(["--check"] if check else [])], files)
    linted = run([ruff, "check", "--no-cache", *([] if check else ["--fix"])], files)
    names_spelled_out = run([sys.executable, "-B", "scripts/check/check_python_names.py", "--"], files)
    return formatted and linted and names_spelled_out


def format_files(files: list[str], check: bool, ruff: str) -> bool:
    """Formats (or checks) each file with its formatter; other files are left out. False when a check or tool failed."""
    rust_files = [file for file in files if file.endswith(".rs")]
    slang_files = [file for file in files if file.endswith(".slang")]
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
    if rust_files:
        passed = format_rust(check) and passed
    if slang_files:
        passed = run([sys.executable, "-B", "scripts/check/check_slang.py", "--"], slang_files) and passed
    counts = (
        f"{len(rust_files)} Rust, {len(slang_files)} Slang, {len(json_files)} JSON data, "
        f"{len(markdown_files)} Markdown, {len(python_files)} Python"
    )
    if passed:
        print(f"format_code: {counts} files OK")
    else:
        print(f"format_code: FAIL, files above are not formatted. {HOW_TO_FIX}")
    return passed


def repository_files() -> list[str]:
    """Every tracked file and every new one that .gitignore does not name."""
    command = ["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"]
    listed = subprocess.run(command, cwd=REPO_ROOT, capture_output=True, check=True).stdout
    return [name for name in listed.decode("utf-8").split("\0") if name and (REPO_ROOT / name).is_file()]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true", help="change nothing, exit 1 if a file is not formatted")
    parser.add_argument("files", nargs="*", help="only these files (after --); default: every file of the repository")
    options = parser.parse_args()
    missing = [file for file in options.files if not (REPO_ROOT / file).is_file()]
    if missing:
        parser.error(f"no such file in the repository: {', '.join(missing)}")

    ruff = os.environ.get("RUFF") or "ruff"
    if shutil.which(ruff) is None:
        print(f"error: {ruff} not found (pip install ruff=={RUFF_VERSION})", file=sys.stderr)
        return 2
    sys.stdout.reconfigure(line_buffering=True)  # keep this script's lines in order with the tools it starts
    return 0 if format_files(options.files or repository_files(), options.check, ruff) else 1


if __name__ == "__main__":
    sys.exit(main())
