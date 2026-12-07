#!/usr/bin/env python3
"""CI only: prints the object files of one clang-tidy shard, one per line, for `cmake --build --target`.

The CI build jobs compile with PLANA_CLANG_TIDY_ON_COMPILE=OFF; each clang-tidy job configures the same preset with
it ON and builds only its shard's objects, so clang-tidy runs on every C++ file exactly once across the shards, with
the same command (and result cache) as a local build. A file's shard comes from a hash of its path relative to the
source directory, so it stays in the same shard (and its cache entry) from run to run.

Usage: clang_tidy_shard.py <build dir> <shard, 1-based> <shard count>
"""

from __future__ import annotations

import hashlib
import json
import sys
from pathlib import Path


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
        # Ninja names an object by its path relative to the build directory; compile_commands.json may give it
        # absolute.
        object_path = Path(output)
        if not object_path.is_absolute():
            object_path = Path(entry["directory"]) / object_path
        try:
            print(object_path.resolve().relative_to(build_directory).as_posix())
        except ValueError:
            print(output)
        selected += 1
    print(f"clang-tidy shard {shard}/{shard_count}: {selected} of {len(entries)} compile commands", file=sys.stderr)
    return 0 if selected else 1


if __name__ == "__main__":
    sys.exit(main())
