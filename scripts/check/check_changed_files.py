#!/usr/bin/env python3
"""Format and clang-tidy checks of the files a branch changes, with the tool versions CI pins.

The format and tidy steps of scripts/check/pre_pr_check.ps1; clang-tidy reads the compile commands of a configured build
(compile_commands.json). Standard library only.

    python -B scripts/check/check_changed_files.py --setup-only          # install the pinned tools, check nothing
    python -B scripts/check/check_changed_files.py --step format  # changed vs origin/main, plus uncommitted/untracked
    python -B scripts/check/check_changed_files.py --step tidy --build-directory build/windows-debug
    python -B scripts/check/check_changed_files.py --step format --step tidy --base <ref> -- <files...>

The first run installs clang-format, clang-tidy and ruff (pins below, same as CI) into build/check_tools/venv; later
runs reuse them. clang-tidy runs the project .clang-tidy plus cmake/ClangTidyCustomChecks.yaml (AGENTS.md naming,
`auto`, games/* bans); a file whose third-party headers this build does not have (a Linux-only file on Windows) is
reported as SKIP, CI still checks it. Exits 1 when a step fails.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import os
import re
import subprocess
import sys
import venv
from pathlib import Path

import format_json

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIRECTORY = REPO_ROOT / "build" / "check_tools"
VENV_DIRECTORY = TOOLS_DIRECTORY / "venv"
PINNED_TOOLS = {"clang-format": "22.1.3", "clang-tidy": "22.1.8", "ruff": "0.16.9"}

CPP_SUFFIXES = (".cpp", ".h", ".hpp", ".inl", ".cc")
TIDY_ROOTS = ("engine/", "tools/", "tests/", "games/")
# Same flags CMakeLists.txt gives clang-tidy: for an MSVC compile command the cl-only flags, for a
# GCC one the GCC-only warning flags (-Wno-maybe-uninitialized), which clang-tidy would report as errors.
# /Y-: clang cannot read cl's precompiled header (PLANA_PRECOMPILED_HEADERS), so it parses the forced-include header.
# -Wno-unknown-argument: clang does not know -pathmap (cmake/CompilerCache.cmake).
MSVC_TIDY_ARGS = [
    "--extra-arg=-Wno-unused-command-line-argument",
    "--extra-arg=-Wno-unknown-argument",
    "--extra-arg=/Y-",
]
GCC_TIDY_ARGS = ["--extra-arg=-Wno-unknown-warning-option", "--removed-arg=-fno-gnu-unique"]
DIAGNOSTIC_LINE = re.compile(r"(error|warning):")
MISSING_HEADER = re.compile(r"'([^']+)' file not found")


def tool_path(name: str) -> Path:
    if os.name == "nt":
        return VENV_DIRECTORY / "Scripts" / f"{name}.exe"
    return VENV_DIRECTORY / "bin" / name


def tool_version_matches(name: str, version: str) -> bool:
    try:
        output = subprocess.run([str(tool_path(name)), "--version"], capture_output=True, text=True, check=False)
    except OSError:
        return False
    return re.search(rf"\b{re.escape(version)}\b", output.stdout) is not None


def ensure_tools() -> None:
    if all(tool_version_matches(name, version) for name, version in PINNED_TOOLS.items()):
        return
    pins = [f"{name}=={version}" for name, version in PINNED_TOOLS.items()]
    print(f"check_changed_files: installing {' '.join(pins)} into {VENV_DIRECTORY}", flush=True)
    venv.create(VENV_DIRECTORY, with_pip=True)
    python = VENV_DIRECTORY / ("Scripts/python.exe" if os.name == "nt" else "bin/python")
    subprocess.run([str(python), "-m", "pip", "install", "--quiet", *pins], check=True)


def git_lines(*args: str) -> list[str]:
    output = subprocess.run(["git", *args], cwd=REPO_ROOT, capture_output=True, text=True, check=True).stdout
    return [line for line in output.splitlines() if line]


def changed_files(base: str) -> list[str]:
    files = set(git_lines("diff", "--name-only", "--diff-filter=ACMR", f"{base}...HEAD"))
    files.update(git_lines("diff", "--name-only", "--diff-filter=ACMR", "HEAD"))
    files.update(git_lines("ls-files", "--others", "--exclude-standard"))
    return sorted(file for file in files if (REPO_ROOT / file).is_file())


def run_status(command: list[str]) -> int:
    return subprocess.run(command, cwd=REPO_ROOT, check=False).returncode


def check_format(files: list[str]) -> bool:
    cpp_files = [file for file in files if file.endswith(CPP_SUFFIXES)]
    json_files = [file for file in files if format_json.is_formatted(file)]
    python_files = [file for file in files if file.endswith(".py")]
    markdown_files = [file for file in files if file.endswith(".md")]
    passed = True
    unformatted = []
    for file in cpp_files:
        if run_status([str(tool_path("clang-format")), "--dry-run", "--Werror", file]) != 0:
            unformatted.append(file)
    if unformatted:
        print(f"  not clang-formatted: {', '.join(unformatted)}")
        passed = False
    if (
        json_files
        and run_status([sys.executable, "-B", "scripts/check/format_json.py", "--check", "--", *json_files]) != 0
    ):
        passed = False
    if (
        markdown_files
        and run_status([sys.executable, "-B", "scripts/check/format_markdown.py", "--check", "--", *markdown_files])
        != 0
    ):
        passed = False
    if python_files:
        ruff = str(tool_path("ruff"))
        python_status = run_status([ruff, "format", "--no-cache", "--check", *python_files])
        python_status |= run_status([ruff, "check", "--no-cache", *python_files])
        python_status |= run_status([sys.executable, "-B", "scripts/check/check_python_names.py", "--", *python_files])
        passed = passed and python_status == 0
    checked = len(cpp_files) + len(json_files) + len(markdown_files) + len(python_files)
    if not passed:
        print(
            "check_changed_files: FAIL format (AGENTS.md rule `mechanical-formatting`): run "
            "scripts/check/format.ps1 or "
            f"scripts/check/format.sh with CLANG_FORMAT={tool_path('clang-format')} RUFF={tool_path('ruff')}"
        )
    else:
        print(f"check_changed_files: PASS format ({checked} C++, JSON data, Markdown and Python files)")
    return passed


def write_tidy_config() -> Path:
    config = TOOLS_DIRECTORY / "clang-tidy-with-custom-checks.yaml"
    base = (REPO_ROOT / ".clang-tidy").read_text(encoding="utf-8")
    custom = (REPO_ROOT / "cmake" / "ClangTidyCustomChecks.yaml").read_text(encoding="utf-8")
    config.write_text(f"{base}\n{custom}", encoding="utf-8")
    return config


def tidy_command(file: str, config: Path, build_directory: Path, msvc: bool) -> list[str]:
    # Headers are not in compile_commands.json; clang-tidy borrows the command of a nearby source file.
    return [
        str(tool_path("clang-tidy")),
        "--quiet",
        "--experimental-custom-checks",
        "--checks=custom-*",
        f"--config-file={config}",
        f"-p={build_directory}",
        *(MSVC_TIDY_ARGS if msvc else GCC_TIDY_ARGS),
        file,
    ]


def run_tidy(file: str, command: list[str]) -> tuple[str, str, list[str]]:
    result = subprocess.run(command, cwd=REPO_ROOT, capture_output=True, text=True, errors="replace", check=False)
    lines = (result.stdout + result.stderr).splitlines()
    missing = next((match.group(1) for line in lines if (match := MISSING_HEADER.search(line))), None)
    if missing is not None:
        return "skip", file, [f"needs {missing}, not in this build; CI checks it"]
    diagnostics = [line for line in lines if DIAGNOSTIC_LINE.search(line)]
    if result.returncode != 0:
        return "fail", file, diagnostics or [f"clang-tidy ended with {result.returncode}", *lines[-10:]]
    return "ok", file, []


def path_key(path: str, base: Path) -> str:
    return os.path.normcase(os.path.abspath(base / path))


def ninja_program(build_directory: Path) -> str:
    cache = (build_directory / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    match = re.search(r"^CMAKE_MAKE_PROGRAM:\w+=(.+)$", cache, re.MULTILINE)
    return match.group(1).strip() if match else "ninja"


def sources_including(headers: list[str], build_directory: Path) -> list[str]:
    """Source files whose last build read one of the headers (Ninja's recorded header dependencies)."""
    if not headers:
        return []
    deps = subprocess.run(
        [ninja_program(build_directory), "-C", str(build_directory), "-t", "deps"],
        capture_output=True,
        text=True,
        errors="replace",
        check=True,
    ).stdout
    entries = json.loads((build_directory / "compile_commands.json").read_text(encoding="utf-8"))
    return sources_reached(headers, deps, entries, build_directory)


def sources_reached(headers: list[str], deps: str, entries: list[dict], build_directory: Path) -> list[str]:
    """Source files under TIDY_ROOTS whose object lists one of the headers in `deps` (`ninja -t deps` output)."""
    wanted = {path_key(header, REPO_ROOT) for header in headers}
    objects: set[str] = set()
    current = ""
    for line in deps.splitlines():
        if line and not line[0].isspace():
            current = line.split(": #deps", 1)[0]
        elif current and path_key(line.strip(), build_directory) in wanted:
            objects.add(path_key(current, build_directory))
    # A precompiled header's own object (cmake_pch.cxx.obj) records its headers; the target's other objects do not list
    # them again, so a header it reaches reaches every object of that target (same <target>.dir folder).
    pch_targets = {
        os.path.dirname(name) + os.sep for name in objects if os.path.basename(name).startswith("cmake_pch.")
    }
    sources = set()
    for entry in entries:
        directory = Path(entry["directory"])
        output = path_key(entry["output"], directory) if "output" in entry else ""
        if output in objects or output.startswith(tuple(pch_targets)):
            relative = Path(os.path.relpath(os.path.abspath(directory / entry["file"]), REPO_ROOT)).as_posix()
            if relative.startswith(TIDY_ROOTS):
                sources.add(relative)
    return sorted(sources)


def check_tidy(files: list[str], build_directory: Path, with_dependents: bool) -> bool:
    tidy_files = [file for file in files if file.endswith(CPP_SUFFIXES) and file.startswith(TIDY_ROOTS)]
    if not (build_directory / "compile_commands.json").is_file():
        missing = build_directory / "compile_commands.json"
        print(f"check_changed_files: FAIL clang-tidy: {missing} not found (configure first)")
        return False
    # The build compiles without clang-tidy (scripts/dev/build.ps1), so the sources a changed header reaches are checked
    # here too: a header change can make an unchanged file fail a check.
    changed_headers = [file for file in tidy_files if not file.endswith((".cpp", ".cc"))]
    dependents = sources_including(changed_headers, build_directory) if with_dependents else []
    tidy_files = sorted(set(tidy_files) | set(dependents))
    msvc = "cl.exe" in (build_directory / "compile_commands.json").read_text(encoding="utf-8")
    config = write_tidy_config()
    counts = {"ok": 0, "skip": 0, "fail": 0}
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        jobs = [pool.submit(run_tidy, file, tidy_command(file, config, build_directory, msvc)) for file in tidy_files]
        for job in jobs:
            status, file, details = job.result()
            counts[status] += 1
            print(f"  {status:<4} {file}" + (f" ({details[0]})" if status == "skip" else ""), flush=True)
            if status == "fail":
                for line in details:
                    print(f"    {line}")
    summary = (
        f"{len(tidy_files)} C++ files ({len(dependents)} reached by a changed header), {counts['skip']} skipped: "
        "headers not in this build"
    )
    if counts["fail"]:
        print(f"check_changed_files: FAIL clang-tidy ({counts['fail']} of {summary})")
        return False
    print(f"check_changed_files: PASS clang-tidy ({summary})")
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--base", default="origin/main", help="compare against this ref (default origin/main)")
    parser.add_argument("--step", action="append", choices=("format", "tidy"), default=[], help="repeatable")
    parser.add_argument("--build-directory", type=Path, help="clang-tidy reads compile_commands.json from here")
    parser.add_argument(
        "--skip-dependents",
        action="store_true",
        help="tidy: leave the unchanged sources a changed header reaches (often hundreds) to CI",
    )
    parser.add_argument("--setup-only", action="store_true", help="install the pinned tools and stop")
    parser.add_argument("files", nargs="*", help="check only these files (after --)")
    options = parser.parse_args()

    TOOLS_DIRECTORY.mkdir(parents=True, exist_ok=True)
    ensure_tools()
    if options.setup_only:
        print(f"check_changed_files: tools ready in {VENV_DIRECTORY}")
        return 0
    if not options.step:
        parser.error("give --step format and/or --step tidy")
    if "tidy" in options.step and options.build_directory is None:
        parser.error("--step tidy needs --build-directory")
    files = sorted(options.files) if options.files else changed_files(options.base)
    passed = True
    if "format" in options.step:
        passed = check_format(files) and passed
    if "tidy" in options.step:
        passed = check_tidy(files, options.build_directory.resolve(), not options.skip_dependents) and passed
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
