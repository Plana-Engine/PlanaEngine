#!/usr/bin/env python3
"""Checks a committed branch before a pull request is opened or pushed (AGENTS.md rule `workflow`).

It merges origin/main into the branch, compares it with the other open pull requests and runs what CI's Lint job and a
test run on this system would find. It stops at the first step that fails. Coverage and the other system are left to CI.

Usage: python scripts/check/pre_pr_check.py
"""

import os
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
PYTHON = [sys.executable, "-B"]
SKIPPED = 2  # exit code of the scripts that need the GitHub CLI
STEPS = (
    ("stack", [*PYTHON, "scripts/check/check_pr_stack.py"]),
    ("fetch", ["git", "fetch", "--quiet", "origin", "main"]),
    ("merge", ["git", "merge", "--no-edit", "origin/main"]),
    ("open-prs", [*PYTHON, "scripts/check/check_open_pr_conflicts.py"]),
    ("format", [*PYTHON, "scripts/check/format_code.py", "--check"]),
    ("clippy", ["cargo", "clippy", "--workspace", "--all-targets", "--locked", "--", "-D", "warnings"]),
    ("tests", ["cargo", "test", "--workspace", "--locked"]),
    ("script-tests", [*PYTHON, "-m", "unittest", "discover", "-s", "tests/scripts"]),
)


def main() -> int:
    os.chdir(REPO_ROOT)
    changes = subprocess.run(["git", "status", "--porcelain"], capture_output=True, text=True, check=True).stdout
    if changes:
        print(f"FAIL committed: commit these first, so that what is checked is what is pushed\n{changes}")
        return 1
    skipped = []
    for name, command in STEPS:
        print(f"== {name}", flush=True)
        code = subprocess.run(command, check=False).returncode
        if code == SKIPPED and name in ("stack", "open-prs"):
            skipped.append(name)
        elif code:
            print(f"FAIL {name}")
            return 1
    print("PASS" + (f", but not checked (no GitHub CLI): {', '.join(skipped)}" if skipped else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
