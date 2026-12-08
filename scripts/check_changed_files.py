#!/usr/bin/env python3
"""Format and clang-tidy checks of the files a branch changes, with the tool versions CI pins.

One implementation for both pre-push checks: scripts/quick_check.sh (cloud sessions, no build: clang-tidy gets the
fallback compile arguments below) and scripts/pre_pr_check.ps1 (PC: clang-tidy reads the windows-debug
compile_commands.json). Standard library only.

    python -B scripts/check_changed_files.py --setup-only          # install the pinned tools, check nothing
    python -B scripts/check_changed_files.py --step format         # changed vs origin/main, plus uncommitted/untracked
    python -B scripts/check_changed_files.py --step tidy --build-directory build/windows-debug
    python -B scripts/check_changed_files.py --step format --step tidy --base <ref> -- <files...>

The first run installs clang-format, clang-tidy and ruff (pins below, same as CI) into build/quick_check/venv; later
runs reuse them. clang-tidy runs the project .clang-tidy plus cmake/ClangTidyCustomChecks.yaml (AGENTS.md naming,
`auto`, games/* bans); a file whose third-party headers are missing (cloud sessions) is reported as SKIP, CI still
checks it. Exits 1 when a step fails.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import os
import re
import subprocess
import sys
import venv
from pathlib import Path

sys.dont_write_bytecode = True
REPO_ROOT = Path(__file__).resolve().parents[1]
TOOLS_DIRECTORY = REPO_ROOT / "build" / "quick_check"
VENV_DIRECTORY = TOOLS_DIRECTORY / "venv"
PINNED_TOOLS = {"clang-format": "22.1.3", "clang-tidy": "22.1.8", "ruff": "0.16.9"}

CPP_SUFFIXES = (".cpp", ".h", ".hpp", ".inl", ".cc")
TIDY_ROOTS = ("engine/", "tools/", "tests/", "games/")
# Same flags CMakeLists.txt gives clang-tidy for an MSVC compile command (C++ exceptions; cl-only flags).
MSVC_TIDY_ARGS = ["--extra-arg=/EHsc", "--extra-arg=/clang:-Wno-unused-command-line-argument"]
# Without a build (cloud sessions): the headless configuration and the headers scripts/quick_check.sh installs.
FALLBACK_DEFINES = [
    "-DPLANA_HEADLESS_ONLY=1",
    "-DPLANA_HAS_COOKER=1",
    "-DGLM_FORCE_RADIANS",
    "-DGLM_FORCE_DEPTH_ZERO_TO_ONE",
    "-DGLM_ENABLE_EXPERIMENTAL",
    "-DJPH_DOUBLE_PRECISION",
    "-DJPH_DEBUG_RENDERER",
    "-DMA_NO_RESOURCE_MANAGER",
    "-DMA_NO_ENCODING",
    "-DMA_NO_DEVICE_IO",
    '-DPLANA_TEST_GOLDEN_DIR="tests/golden"',
    '-DPLANA_TEST_CONTENT_DIR="content"',
    '-DPLANA_TEST_SCENE_DIR="tests/scenes"',
    '-DPLANA_TEST_MOTION_BASELINE_PATH="tests/games/third_person_sample/motion_quality_baseline.json"',
    '-DPLANA_TEST_STAGED_CONTENT_DIR="content"',
    '-DPLANA_SHADER_SOURCE_DIR="engine/render/shaders"',
]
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
    json_files = [file for file in files if file.endswith(".json") and file.startswith(("content/", "games/"))]
    python_files = [file for file in files if file.endswith(".py")]
    passed = True
    unformatted = []
    for file in cpp_files:
        if run_status([str(tool_path("clang-format")), "--dry-run", "--Werror", file]) != 0:
            unformatted.append(file)
    if unformatted:
        print(f"  not clang-formatted: {', '.join(unformatted)}")
        passed = False
    if json_files and run_status([sys.executable, "-B", "scripts/format_json.py", "--check", "--", *json_files]) != 0:
        passed = False
    if python_files:
        ruff = str(tool_path("ruff"))
        python_status = run_status([ruff, "format", "--no-cache", "--check", *python_files])
        python_status |= run_status([ruff, "check", "--no-cache", *python_files])
        # Spelled-out names (AGENTS.md rule `names`).
        python_status |= run_status([sys.executable, "-B", "scripts/check_python_names.py", "--", *python_files])
        passed = passed and python_status == 0
    checked = len(cpp_files) + len(json_files) + len(python_files)
    if not passed:
        print(
            "check_changed_files: FAIL format (AGENTS.md rule `mechanical-formatting`): run scripts/format.ps1 or "
            f"scripts/format.sh with CLANG_FORMAT={tool_path('clang-format')} RUFF={tool_path('ruff')}"
        )
    else:
        print(f"check_changed_files: PASS format ({checked} C++, JSON data and Python files)")
    return passed


def write_tidy_config() -> Path:
    config = TOOLS_DIRECTORY / "clang-tidy-with-custom-checks.yaml"
    base = (REPO_ROOT / ".clang-tidy").read_text(encoding="utf-8")
    custom = (REPO_ROOT / "cmake" / "ClangTidyCustomChecks.yaml").read_text(encoding="utf-8")
    config.write_text(f"{base}\n{custom}", encoding="utf-8")
    return config


def fallback_compile_args(file: str) -> list[str]:
    include_dirs = ["tests/support", "games"]
    for pattern in ("engine/*/include", "tools/*/include", "games/*/include", "engine/*/src", "tools/*/src"):
        include_dirs += sorted(path.relative_to(REPO_ROOT).as_posix() for path in REPO_ROOT.glob(pattern))
    language = ["-x", "c++-header"] if file.endswith((".h", ".hpp", ".inl")) else []
    return [
        *language,
        "-std=c++20",
        *FALLBACK_DEFINES,
        *(f"-I{directory}" for directory in include_dirs),
        f"-isystem{TOOLS_DIRECTORY / 'include'}",
        f"-isystem{TOOLS_DIRECTORY / 'jolt'}",
        "-isystem/usr/include/opus",
    ]


def tidy_command(file: str, config: Path, build_directory: Path | None, msvc: bool) -> list[str]:
    command = [
        str(tool_path("clang-tidy")),
        "--quiet",
        "--experimental-custom-checks",
        "--checks=custom-*",
        f"--config-file={config}",
    ]
    if build_directory is None:
        return [*command, file, "--", *fallback_compile_args(file)]
    # Headers are not in compile_commands.json; clang-tidy borrows the command of a nearby source file.
    return [*command, f"-p={build_directory}", *(MSVC_TIDY_ARGS if msvc else []), file]


def run_tidy(file: str, command: list[str]) -> tuple[str, str, list[str]]:
    result = subprocess.run(command, cwd=REPO_ROOT, capture_output=True, text=True, errors="replace", check=False)
    # Catch2 3.x from apt trips this inside its own comparison macros; CI's vcpkg Catch2 does not.
    lines = [line for line in (result.stdout + result.stderr).splitlines() if "bugprone-chained-comparison" not in line]
    missing = next((match.group(1) for line in lines if (match := MISSING_HEADER.search(line))), None)
    if missing is not None:
        return "skip", file, [f"needs {missing}, not installed here; CI checks it"]
    diagnostics = [line for line in lines if DIAGNOSTIC_LINE.search(line)]
    if result.returncode != 0 and diagnostics:
        return "fail", file, diagnostics
    return "ok", file, []


def check_tidy(files: list[str], build_directory: Path | None) -> bool:
    tidy_files = [file for file in files if file.endswith(CPP_SUFFIXES) and file.startswith(TIDY_ROOTS)]
    if build_directory is not None and not (build_directory / "compile_commands.json").is_file():
        missing = build_directory / "compile_commands.json"
        print(f"check_changed_files: FAIL clang-tidy: {missing} not found (configure first)")
        return False
    msvc = build_directory is not None and "cl.exe" in (build_directory / "compile_commands.json").read_text(
        encoding="utf-8"
    )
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
    summary = f"{len(tidy_files)} C++ files, {counts['skip']} skipped for missing third-party headers"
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
    files = sorted(options.files) if options.files else changed_files(options.base)
    build_directory = options.build_directory.resolve() if options.build_directory else None
    passed = True
    if "format" in options.step:
        passed = check_format(files) and passed
    if "tidy" in options.step:
        passed = check_tidy(files, build_directory) and passed
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
