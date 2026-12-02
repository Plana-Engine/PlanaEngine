#!/usr/bin/env python3
"""result cache for the clang-tidy run CMake attaches to every compile (CMAKE_CXX_CLANG_TIDY).

CMake calls clang-tidy as `<clang-tidy> <args...> <source> -- <compiler> <compile args...>`. When the
PLANA_CLANG_TIDY_CACHE_DIR environment variable is set, CMakeLists.txt puts this script in front of that command.
The script hashes everything the result depends on and skips clang-tidy when an earlier run with the same hash
passed:
  - the clang-tidy version, its arguments, and the contents of every config file it reads (--config-file and each
    .clang-tidy from the source directory up to the filesystem root);
  - the full compile command;
  - the contents of every file the translation unit includes (system and vcpkg headers too), as listed by the
    compiler (`-M` for GCC/Clang, `/showIncludes` for MSVC).
Only passing runs are stored, together with their output, so a cached result replays exactly what clang-tidy
printed. Failing runs always run again. Any error while computing the hash falls back to running clang-tidy.

Known gap: the include list comes from the real compiler, so a header that only clang-tidy's parser includes
(e.g. under `#if defined(__clang__)` with GCC) is not hashed. CI therefore runs main pushes with an empty cache,
which checks every file with clang-tidy again.
"""

from __future__ import annotations

import base64
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

CACHE_FORMAT = "plana-clang-tidy-cache-v1"
MSVC_DRIVERS = {"cl", "cl.exe", "clang-cl", "clang-cl.exe"}
# English and localized `/showIncludes` lines look like "<word>: <words>: <path>".
SHOW_INCLUDES_LINE = re.compile(r"^[^:]+:[^:]+:\s+(.*\S)\s*$")


def record(outcome: str) -> None:
    """Appends 'h' (hit) or 'm' (miss) to PLANA_CLANG_TIDY_CACHE_STATS when CI asks for hit counts."""
    stats_path = os.environ.get("PLANA_CLANG_TIDY_CACHE_STATS", "")
    if stats_path:
        try:
            with open(stats_path, "a", encoding="ascii") as stats:
                stats.write(outcome)
        except OSError:
            pass


def run_tidy(tidy_cmd: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(tidy_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)


def forward(result: subprocess.CompletedProcess | dict) -> None:
    if isinstance(result, dict):
        stdout = base64.b64decode(result["stdout"])
        stderr = base64.b64decode(result["stderr"])
    else:
        stdout = result.stdout
        stderr = result.stderr
    sys.stdout.buffer.write(stdout)
    sys.stdout.buffer.flush()
    sys.stderr.buffer.write(stderr)
    sys.stderr.buffer.flush()


def gcc_dependencies(compile_cmd: list[str]) -> list[str]:
    cmd: list[str] = []
    skip = False
    for arg in compile_cmd:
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
        cmd.append(arg)
    with tempfile.TemporaryDirectory() as temp_dir:
        dep_file = os.path.join(temp_dir, "deps.d")
        subprocess.run(cmd + ["-M", "-MF", dep_file], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
        text = Path(dep_file).read_text(encoding="utf-8", errors="surrogateescape")
    text = text.replace("\\\n", " ").replace("\\\r\n", " ")
    _, _, rule = text.partition(": ")
    # Make-style escaping: "\ " is a space inside a path.
    paths = [token.replace("\0", " ") for token in rule.replace("\\ ", "\0").split()]
    return paths


def msvc_dependencies(compile_cmd: list[str]) -> list[str]:
    cmd: list[str] = []
    for arg in compile_cmd:
        lower = arg.lower()
        if lower in ("/c", "-c", "/showincludes", "-showincludes"):
            continue
        if lower.startswith(("/fo", "-fo", "/fd", "-fd")):
            continue
        cmd.append(arg)
    result = subprocess.run(
        cmd + ["/E", "/showIncludes"], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, check=True
    )
    paths: list[str] = []
    for line in result.stderr.decode("utf-8", errors="replace").splitlines():
        match = SHOW_INCLUDES_LINE.match(line)
        if match and os.path.isfile(match.group(1)):
            paths.append(match.group(1))
    return paths


def hash_file(hasher, path_text: str) -> None:
    hasher.update(b"\0file\0" + os.path.abspath(path_text).encode("utf-8", errors="surrogateescape") + b"\0")
    with open(path_text, "rb") as file:
        hasher.update(hashlib.sha256(file.read()).digest())


def compute_key(tidy_cmd: list[str], compile_cmd: list[str]) -> str:
    hasher = hashlib.sha256()
    hasher.update(CACHE_FORMAT.encode())
    version = subprocess.run([tidy_cmd[0], "--version"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=True)
    hasher.update(b"\0version\0" + version.stdout)
    hasher.update(b"\0tidy\0" + json.dumps(tidy_cmd).encode("utf-8", errors="surrogateescape"))
    hasher.update(b"\0compile\0" + json.dumps(compile_cmd).encode("utf-8", errors="surrogateescape"))

    source = tidy_cmd[-1]
    for arg in tidy_cmd[1:]:
        if arg.startswith("--config-file="):
            hash_file(hasher, arg.split("=", 1)[1])
    directory = Path(source).resolve().parent
    while True:
        candidate = directory / ".clang-tidy"
        if candidate.is_file():
            hash_file(hasher, str(candidate))
        if directory.parent == directory:
            break
        directory = directory.parent

    driver = os.path.basename(compile_cmd[0]).lower()
    dependencies = msvc_dependencies(compile_cmd) if driver in MSVC_DRIVERS else gcc_dependencies(compile_cmd)
    dependencies.append(source)
    for dependency in sorted({os.path.abspath(item) for item in dependencies}):
        hash_file(hasher, dependency)
    return hasher.hexdigest()


def main() -> int:
    args = sys.argv[1:]
    cache_dir = os.environ.get("PLANA_CLANG_TIDY_CACHE_DIR", "")
    if not args:
        print("usage: clang_tidy_cache.py <clang-tidy> [args...] <source> -- <compiler> [args...]", file=sys.stderr)
        return 2
    if not cache_dir or "--" not in args:
        result = run_tidy(args)
        forward(result)
        return result.returncode

    separator = args.index("--")
    tidy_cmd = args[:separator]
    compile_cmd = args[separator + 1 :]
    try:
        key = compute_key(tidy_cmd, compile_cmd)
    except (OSError, subprocess.CalledProcessError, ValueError) as error:
        print(f"clang_tidy_cache: hashing failed ({error}); running clang-tidy uncached", file=sys.stderr)
        key = ""

    entry = Path(cache_dir) / key[:2] / f"{key}.json" if key else None
    if entry is not None and entry.is_file():
        try:
            forward(json.loads(entry.read_text(encoding="utf-8")))
            record("h")
            return 0
        except (OSError, ValueError, KeyError):
            pass

    record("m")
    result = run_tidy(args)
    forward(result)
    if entry is not None and result.returncode == 0:
        try:
            entry.parent.mkdir(parents=True, exist_ok=True)
            payload = {
                "stdout": base64.b64encode(result.stdout).decode("ascii"),
                "stderr": base64.b64encode(result.stderr).decode("ascii"),
            }
            with tempfile.NamedTemporaryFile("w", dir=entry.parent, delete=False, encoding="utf-8") as temp:
                json.dump(payload, temp)
            os.replace(temp.name, entry)
        except OSError as error:
            print(f"clang_tidy_cache: could not store result ({error})", file=sys.stderr)
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
