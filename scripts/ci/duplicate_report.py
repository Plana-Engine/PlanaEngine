#!/usr/bin/env python3
"""Reports copy-pasted code blocks with jscpd. Report only: always exits 0.

    python3 scripts/ci/duplicate_report.py                # print the report
    python3 scripts/ci/duplicate_report.py --summary FILE  # also append it as Markdown (CI: $GITHUB_STEP_SUMMARY)

Needs Node.js (runs the pinned jscpd through npx). Scans engine/, games/, tools/ (C++ and .slang) and
scripts/ (Python). tests/ is left out on purpose: repeated test setup
is expected. jscpd's raw JSON goes to a temporary folder that is deleted afterwards.

A listed block is a hint, not a rule violation. Merge it only when both copies must stay identical (one rule,
one owner function); two pieces of code that merely look alike today may be better left apart.
"""

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

JSCPD = "jscpd@4.3.0"
ROOT = Path(__file__).resolve().parents[2]
SCAN_DIRS = ["engine", "games", "tools", "scripts"]
ARGS = [
    "--formats-exts",
    "cpp:cpp,h,hpp;c:slang;python:py",
    "--min-tokens",
    "50",
    # jscpd silently skips files over 1000 lines by default, which hides the largest (most clone-prone) files.
    "--max-lines",
    "100000",
    "--max-size",
    "4mb",
    "--gitignore",
    "--silent",
    "--reporters",
    "json",
]
MAX_LISTED = 40


def run_jscpd(output_directory: Path, root: Path = ROOT) -> dict | None:
    """Scans `root` (the repository, or an extracted older snapshot of it; scripts/ci/quality_trend.py passes one)."""
    npx = shutil.which("npx")
    if npx is None:
        print("duplicate report: npx not found; install Node.js to run it.")
        return None
    # An older snapshot may lack some folders (games/ is newer than engine/); jscpd stops on a missing path.
    scan_dirs = [name for name in SCAN_DIRS if (root / name).is_dir()]
    command = [npx, "--yes", JSCPD, *scan_dirs, *ARGS, "--output", str(output_directory)]
    process = subprocess.run(command, cwd=root, capture_output=True, encoding="utf-8")
    report = output_directory / "jscpd-report.json"
    if not report.is_file():
        print(f"duplicate report: jscpd failed (exit {process.returncode})\n{process.stdout}\n{process.stderr}")
        return None
    return json.loads(report.read_text(encoding="utf-8"))


def location(f: dict) -> str:
    # Only the start line: jscpd's end line for the second copy is sometimes wrong (smaller than the start).
    return f"{f['name']}:{f['start']}"


def build_markdown(data: dict, elapsed_sec: float) -> str:
    clones = data.get("duplicates", [])
    cross = sorted((c for c in clones if c["firstFile"]["name"] != c["secondFile"]["name"]), key=lambda c: -c["tokens"])
    same = [c for c in clones if c["firstFile"]["name"] == c["secondFile"]["name"]]
    total = data["statistics"]["total"]

    lines = [
        "## Duplicate code report (jscpd, report only)",
        "",
        f"{total['clones']} copied blocks ({total['percentage']:.2f}% of {total['lines']} lines) in "
        f"{total['sources']} files, {elapsed_sec:.1f}s. Copies across files: {len(cross)}, within one file: "
        f"{len(same)}. tests/ is not scanned.",
        "",
        "Merge a block only when both copies must stay identical. This check never fails the build.",
        "",
    ]
    if cross:
        lines += [
            "### Copies across files (largest first)",
            "",
            "| Lines | Tokens | First | Second |",
            "|---:|---:|---|---|",
        ]
        for c in cross[:MAX_LISTED]:
            lines.append(
                f"| {c['lines']} | {c['tokens']} | `{location(c['firstFile'])}` | `{location(c['secondFile'])}` |"
            )
        if len(cross) > MAX_LISTED:
            lines.append(f"\n...and {len(cross) - MAX_LISTED} more.")
        lines.append("")
    if same:
        by_file: dict[str, int] = {}
        for c in same:
            by_file[c["firstFile"]["name"]] = by_file.get(c["firstFile"]["name"], 0) + 1
        lines += ["### Copies within one file", "", "| File | Blocks |", "|---|---:|"]
        for name, count in sorted(by_file.items(), key=lambda kv: (-kv[1], kv[0])):
            lines.append(f"| `{name}` | {count} |")
        lines.append("")
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--summary", type=Path, help="append the Markdown report to this file")
    args = parser.parse_args()

    output_directory = Path(tempfile.mkdtemp(prefix="plana-jscpd-"))
    try:
        start = time.monotonic()
        data = run_jscpd(output_directory)
        elapsed_sec = time.monotonic() - start
    finally:
        shutil.rmtree(output_directory, ignore_errors=True)
    if data is None:
        return 0

    text = build_markdown(data, elapsed_sec)
    print(text)
    if args.summary:
        with args.summary.open("a", encoding="utf-8") as f:
            f.write(text + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
