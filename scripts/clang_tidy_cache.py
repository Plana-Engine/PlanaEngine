#!/usr/bin/env python3
"""Result cache for the clang-tidy run CMake attaches to every compile (CMAKE_CXX_CLANG_TIDY).

CMake calls clang-tidy as `<clang-tidy> <args...> <source> -- <compiler> <compile args...>`. When the build has
a clang-tidy cache directory (CMakeLists.txt), CMake puts this script and `--cache-dir=<dir>` in front of that
command, and it skips clang-tidy when an earlier passing run had exactly the same inputs:
  - the command: clang-tidy version and arguments, the contents of every config file it reads (--config-file and
    each .clang-tidy from the source directory up to the filesystem root), and the full compile command;
  - the contents of every file the translation unit includes (system and vcpkg headers too).
Like ccache's direct mode, a passing run stores, per command, the list of included files with their content hashes
and clang-tidy's output. A later run with the same command is a hit when every listed file still has the same
content, so hits never run the preprocessor. Misses run clang-tidy, then list the includes with the real compiler
(`-M` for GCC/Clang, `/showIncludes` for MSVC). Failing runs are never stored. Any error falls back to running
clang-tidy uncached. Entries no run has hit for 30 days are deleted.

Every path under the source tree (the build directory included) is stored with the source root replaced by a
placeholder, in the key, the listed includes and the stored output, so git worktrees of one repository share entries.

Known gaps: a header that only clang-tidy's parser includes (e.g. under `#if defined(__clang__)` with GCC), or a
new header that would now shadow a listed one earlier on the include path, is not seen. CI therefore runs main
pushes with an empty cache, which checks every file with clang-tidy again.

Optional CI diagnostics: PLANA_CLANG_TIDY_CACHE_STATS gets one 'h' (hit) or 'm' (miss) per call, and
PLANA_CLANG_TIDY_CACHE_LOG one line per miss saying why.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

CACHE_FORMAT = "plana-clang-tidy-cache-v3"
MSVC_DRIVERS = {"cl", "cl.exe", "clang-cl", "clang-cl.exe"}
# English and localized `/showIncludes` lines look like "<word>: <words>: <path>".
SHOW_INCLUDES_LINE = re.compile(r"^[^:]+:[^:]+:\s+(.*\S)\s*$")
# The root as this script was invoked, which replayed output names; its resolved form (a Windows 8.3 short name such as
# C:\Users\RUNNER~1 resolves to the long one) is matched too.
SOURCE_ROOT = Path(os.path.abspath(__file__)).parent.parent
SOURCE_ROOT_PLACEHOLDER = "<plana-source-root>"
PRUNE_INTERVAL_SEC = 24 * 60 * 60
PRUNE_AFTER_SEC = 30 * PRUNE_INTERVAL_SEC


def source_root_pattern(*roots: Path) -> re.Pattern[str]:
    """Matches the source root as commands spell it: either slash, any case on Windows, not inside a longer name."""
    spellings = sorted({spelling for root in roots for spelling in (str(root), root.as_posix())}, key=len, reverse=True)
    flags = re.IGNORECASE if os.name == "nt" else 0
    return re.compile("(?:" + "|".join(re.escape(spelling) for spelling in spellings) + r")(?![\w.-])", flags)


SOURCE_ROOT_PATTERN = source_root_pattern(SOURCE_ROOT, SOURCE_ROOT.resolve())


def portable_text(text: str) -> str:
    return SOURCE_ROOT_PATTERN.sub(lambda _: SOURCE_ROOT_PLACEHOLDER, text)


def local_text(text: str) -> str:
    return text.replace(SOURCE_ROOT_PLACEHOLDER, str(SOURCE_ROOT))


def portable_output(output: bytes) -> str:
    return portable_text(output.decode("utf-8", errors="surrogateescape"))


def local_output(output: str) -> bytes:
    return local_text(output).encode("utf-8", errors="surrogateescape")


def append_environment_file(variable: str, text: str) -> None:
    path = os.environ.get(variable, "")
    if path:
        try:
            with open(path, "a", encoding="utf-8") as file:
                file.write(text)
        except OSError:
            pass


def record_hit() -> None:
    append_environment_file("PLANA_CLANG_TIDY_CACHE_STATS", "h")


def record_miss(source: str, reason: str) -> None:
    append_environment_file("PLANA_CLANG_TIDY_CACHE_STATS", "m")
    append_environment_file("PLANA_CLANG_TIDY_CACHE_LOG", f"miss {source}: {reason}\n")


def run_tidy(tidy_command: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(tidy_command, capture_output=True, check=False)


def forward(stdout: bytes, stderr: bytes) -> None:
    sys.stdout.buffer.write(stdout)
    sys.stdout.buffer.flush()
    sys.stderr.buffer.write(stderr)
    sys.stderr.buffer.flush()


def file_digest(path: str) -> str:
    with open(path, "rb") as file:
        return hashlib.sha256(file.read()).hexdigest()


def gcc_dependencies(compile_command: list[str]) -> list[str]:
    command: list[str] = []
    skip = False
    for arg in compile_command:
        if skip:
            skip = False
            continue
        if arg in ("-o", "-MF", "-MT", "-MQ"):
            skip = True
            continue
        if arg in ("-c", "-MD", "-MMD") or arg.startswith(("-MF", "-MT", "-MQ")):
            continue
        if arg.startswith("-o") and len(arg) > 2:
            continue
        command.append(arg)
    with tempfile.TemporaryDirectory() as temporary_directory:
        dependency_file = os.path.join(temporary_directory, "deps.d")
        subprocess.run(
            command + ["-M", "-MF", dependency_file], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True
        )
        text = Path(dependency_file).read_text(encoding="utf-8", errors="surrogateescape")
    text = text.replace("\\\r\n", " ").replace("\\\n", " ")
    _, _, rule = text.partition(": ")
    # Make-style escaping: "\ " is a space inside a path.
    return [token.replace("\0", " ") for token in rule.replace("\\ ", "\0").split()]


def msvc_dependencies(compile_command: list[str]) -> list[str]:
    command: list[str] = []
    for arg in compile_command:
        lower = arg.lower()
        if lower in ("/c", "-c", "/showincludes", "-showincludes"):
            continue
        if lower.startswith(("/fo", "-fo", "/fd", "-fd")):
            continue
        command.append(arg)
    result = subprocess.run(
        command + ["/E", "/showIncludes"], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, check=True
    )
    paths: list[str] = []
    for line in result.stderr.decode("utf-8", errors="replace").splitlines():
        match = SHOW_INCLUDES_LINE.match(line)
        if match and os.path.isfile(match.group(1)):
            paths.append(match.group(1))
    return paths


def command_key(tidy_command: list[str], compile_command: list[str]) -> str:
    hasher = hashlib.sha256()
    hasher.update(CACHE_FORMAT.encode())
    version = subprocess.run(
        [tidy_command[0], "--version"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=True
    )
    hasher.update(b"\0version\0" + version.stdout)
    for label, command in ((b"tidy", tidy_command), (b"compile", compile_command)):
        portable_command = json.dumps([portable_text(arg) for arg in command])
        hasher.update(b"\0" + label + b"\0" + portable_command.encode("utf-8", errors="surrogateescape"))
    config_files = [arg.split("=", 1)[1] for arg in tidy_command[1:] if arg.startswith("--config-file=")]
    directory = Path(tidy_command[-1]).resolve().parent
    while True:
        candidate = directory / ".clang-tidy"
        if candidate.is_file():
            config_files.append(str(candidate))
        if directory.parent == directory:
            break
        directory = directory.parent
    for config in config_files:
        hasher.update(b"\0config\0" + portable_text(os.path.abspath(config)).encode("utf-8", errors="surrogateescape"))
        hasher.update(file_digest(config).encode())
    return hasher.hexdigest()


def first_changed_input(dependencies: dict[str, str]) -> str:
    """Returns the first listed include whose content changed, or "" when all match."""
    for portable_path, digest in dependencies.items():
        path = local_text(portable_path)
        try:
            if file_digest(path) != digest:
                return path
        except OSError:
            return path
    return ""


def store(
    entry: Path, tidy_command: list[str], compile_command: list[str], result: subprocess.CompletedProcess
) -> None:
    driver = os.path.basename(compile_command[0]).lower()
    listed = msvc_dependencies(compile_command) if driver in MSVC_DRIVERS else gcc_dependencies(compile_command)
    listed.append(tidy_command[-1])
    dependencies = {
        portable_text(path): file_digest(path) for path in sorted({os.path.abspath(item) for item in listed})
    }
    payload = {
        "dependencies": dependencies,
        "stdout": portable_output(result.stdout),
        "stderr": portable_output(result.stderr),
    }
    entry.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile("w", dir=entry.parent, delete=False, encoding="utf-8") as temporary_file:
        json.dump(payload, temporary_file)
    os.replace(temporary_file.name, entry)


def prune(cache_directory: Path) -> None:
    """At most once a day, deletes entries no run has hit or stored for 30 days."""
    marker = cache_directory / ".last-prune"
    now = time.time()
    if marker.is_file() and now - marker.stat().st_mtime < PRUNE_INTERVAL_SEC:
        return
    marker.touch()
    for entry in cache_directory.glob("*/*.json"):
        if now - entry.stat().st_mtime > PRUNE_AFTER_SEC:
            entry.unlink(missing_ok=True)


def main() -> int:
    args = sys.argv[1:]
    cache_directory = ""
    if args and args[0].startswith("--cache-dir="):
        cache_directory = args.pop(0).split("=", 1)[1]
    if not args:
        print(
            "usage: clang_tidy_cache.py [--cache-dir=DIR] <clang-tidy> [args...] <source> -- <compiler> [args...]",
            file=sys.stderr,
        )
        return 2
    if not cache_directory or "--" not in args:
        result = run_tidy(args)
        forward(result.stdout, result.stderr)
        return result.returncode

    separator = args.index("--")
    tidy_command = args[:separator]
    compile_command = args[separator + 1 :]
    source = tidy_command[-1]

    entry: Path | None = None
    reason = ""
    try:
        key = command_key(tidy_command, compile_command)
        entry = Path(cache_directory) / key[:2] / f"{key}.json"
        if not entry.is_file():
            reason = "no entry for this command"
        else:
            cached = json.loads(entry.read_text(encoding="utf-8"))
            changed = first_changed_input(cached["dependencies"])
            if not changed:
                os.utime(entry)
                forward(local_output(cached["stdout"]), local_output(cached["stderr"]))
                record_hit()
                return 0
            reason = f"changed {changed}"
    except (OSError, subprocess.CalledProcessError, ValueError, KeyError) as error:
        reason = f"lookup failed ({error})"

    record_miss(source, reason)
    result = run_tidy(args)
    forward(result.stdout, result.stderr)
    if entry is not None and result.returncode == 0:
        try:
            store(entry, tidy_command, compile_command, result)
            prune(Path(cache_directory))
        except (OSError, subprocess.CalledProcessError, ValueError) as error:
            append_environment_file("PLANA_CLANG_TIDY_CACHE_LOG", f"store {source}: failed ({error})\n")
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
