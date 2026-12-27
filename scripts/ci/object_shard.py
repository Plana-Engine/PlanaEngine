#!/usr/bin/env python3
"""CI only: prints the object files of one shard of a build, one per line, for `cmake --build --target`.

The clang-tidy jobs and the compile jobs each build only their shard's objects, so every C++ file is checked or compiled
exactly once across the shards. A file's shard comes from a hash of its path relative to the source directory, so it
stays in the same shard (and its cache entry) from run to run.

It also takes the steps no C++ file reads the output of out of what an object waits for in build.ninja: those that cook,
check or copy content run the cooker, and the list of engine functions for game DLLs reads most engine objects, so every
shard would first compile those too.

Usage: object_shard.py <build dir> <shard, 1-based> <shard count>
"""

from __future__ import annotations

import hashlib
import json
import re
import sys
from pathlib import Path

STEP_NO_OBJECT_NEEDS = re.compile(r" (?:(?:\S*[/\\])?plana_(?:cook_|check_|stage_|engine_exports)\S+|bin[/\\]\S+)")


def remove_steps_no_object_needs(build_file: Path) -> None:
    lines = build_file.read_text(encoding="utf-8").splitlines(keepends=True)
    with build_file.open("w", encoding="utf-8", newline="") as file:
        for line in lines:
            waits_for = line.startswith("build cmake_object_order_depends_target_")
            file.write(STEP_NO_OBJECT_NEEDS.sub("", line) if waits_for else line)


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2
    build_directory = Path(sys.argv[1]).resolve()
    shard = int(sys.argv[2])
    shard_count = int(sys.argv[3])
    if shard_count < 1 or not 1 <= shard <= shard_count:
        print(f"shard {shard} of {shard_count} is out of range", file=sys.stderr)
        return 2
    source_directory = Path(__file__).resolve().parents[2]
    entries = json.loads((build_directory / "compile_commands.json").read_text(encoding="utf-8"))
    remove_steps_no_object_needs(build_directory / "build.ninja")
    selected = 0
    for entry in entries:
        source = Path(entry["file"])
        if not source.is_absolute():
            source = Path(entry["directory"]) / source
        if source.suffix.lower() not in {".cpp", ".cc", ".cxx"}:
            continue
        output = entry.get("output")
        if not output:
            print(f"compile_commands.json has no output for {source} (needs CMake 3.20+)", file=sys.stderr)
            return 1
        try:
            key = source.resolve().relative_to(source_directory).as_posix()
        except ValueError:
            key = source.as_posix()
        if int(hashlib.sha256(key.encode("utf-8")).hexdigest(), 16) % shard_count != shard - 1:
            continue
        object_path = Path(output)
        if not object_path.is_absolute():
            object_path = Path(entry["directory"]) / object_path
        try:
            print(object_path.resolve().relative_to(build_directory).as_posix())
        except ValueError:
            print(output)
        selected += 1
    print(f"shard {shard}/{shard_count}: {selected} of {len(entries)} compile commands", file=sys.stderr)
    return 0 if selected else 1


if __name__ == "__main__":
    sys.exit(main())
