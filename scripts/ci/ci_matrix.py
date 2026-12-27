"""CI only: the Windows and Linux jobs of one CI run (.github/workflows/ci.yml), by event.

Prints `<jobs>=<json>` lines for $GITHUB_OUTPUT (`windows=...`, `linux=...`, ...); each is the matrix of those jobs. A
job that a run does not need is not in its matrix at all, so no step has to skip itself; a matrix without any job is an
empty value, which skips the whole job.

  pull_request   clang-tidy on Linux, which also compiles every file.
  merge_group    the debug build and all its tests on Windows and Linux, and the changed-line coverage. Several jobs
                 compile the objects first. ci.yml adds clang-tidy on Windows for the C++ files the entry changes.
  push           main, after the merge: what rarely fails or takes long, so clang-tidy, windows-release (build + tests),
                 the shipping games, the review movies and the sanitizers. main-health.yml runs failed jobs once more,
                 then reports them.
  dispatch       all of it.
  schedule       all of it, and the Windows tests on a software Vulkan driver, in four parts (`tests with drawing`).

usage: ci_matrix.py <event name>
"""

import json
import sys

LINUX_TIDY_PARTS = 6
LINUX_COMPILE_PARTS = 3  # divides LINUX_TIDY_PARTS, so that a compile job's objects are those of two clang-tidy jobs
WINDOWS_COMPILE_PARTS = 4


def build(system: str, preset: str, name: str = "build") -> dict:
    return {"preset": preset, "name": name, "cache": f"build-cache-{system}-{preset}"}


def object_shards(system: str, preset: str, shards: int, tidy: bool) -> list[dict]:
    """The jobs that compile the preset's objects between them, with clang-tidy or without."""
    name, cache = ("clang-tidy", "tidy-cache") if tidy else ("compile", "compile-cache")
    return [
        {
            "preset": preset,
            "name": f"{name} {shard}/{shards}",
            "cache": f"{cache}-{system}-{preset}-{shard}",
            "object_shard": shard,
            "shards": shards,
            "tidy": tidy,
        }
        for shard in range(1, shards + 1)
    ]


def test_shards(preset: str, shards: int) -> list[dict]:
    return [
        {"preset": preset, "name": f"tests {shard}/{shards}", "test_shard": shard, "shards": shards}
        for shard in range(1, shards + 1)
    ]


def matrix(jobs: list[dict]) -> str:
    return json.dumps({"include": jobs}) if jobs else ""


def main() -> int:
    event = sys.argv[1]
    everything = event in ("workflow_dispatch", "schedule")
    before_merge = everything or event == "merge_group"
    after_merge = everything or event == "push"

    windows_compiles = []
    windows = []
    linux = []
    debug_compiles = []
    debug_builds = []
    debug_tests = []
    sanitizer_builds = []
    sanitizer_tests = []
    if event != "merge_group":
        linux += object_shards("linux", "headless-debug", LINUX_TIDY_PARTS, tidy=True)
    if before_merge:
        windows_build = build("win", "windows-debug")
        linux_build = build("linux", "headless-debug")
        if event == "merge_group":
            windows_compiles += object_shards("win", "windows-debug", WINDOWS_COMPILE_PARTS, tidy=False)
            windows_build["compiled_by"] = "compile-cache-win-windows-debug-*"
            for job in object_shards("linux", "headless-debug", LINUX_COMPILE_PARTS, tidy=False):
                tidy_parts = range(job["object_shard"], LINUX_TIDY_PARTS + 1, LINUX_COMPILE_PARTS)
                tidy_caches = [f"tidy-cache-linux-headless-debug-{part}" for part in tidy_parts]
                debug_compiles.append({**job, "objects_from": " ".join(tidy_caches)})
            linux_build["compiled_by"] = "compile-cache-linux-headless-debug-*"
        windows.append(windows_build)
        debug_builds.append(linux_build)
        debug_tests += test_shards("headless-debug", 8)
    if after_merge:
        windows += [*object_shards("win", "windows-debug", 3, tidy=True), build("win", "windows-release")]
        linux.append(build("linux", "headless-release", "shipping games"))
        sanitizer_builds += [
            build("linux", "headless-sanitize-address"),
            build("linux", "headless-sanitize-thread"),
        ]
        # The tests start when both builds are done, so ThreadSanitizer (the longer tests) gets enough shards to end
        # with AddressSanitizer.
        sanitizer_tests += test_shards("headless-sanitize-address", 6) + test_shards("headless-sanitize-thread", 5)
    if event == "schedule":
        windows += [
            {**build("win", "windows-debug"), **part, "name": f"tests with drawing {part['test_shard']}/4"}
            for part in test_shards("windows-debug", 4)
        ]

    print(f"windows_compiles={matrix(windows_compiles)}")
    print(f"windows={matrix(windows)}")
    print(f"linux={matrix(linux)}")
    print(f"debug_compiles={matrix(debug_compiles)}")
    print(f"debug_builds={matrix(debug_builds)}")
    print(f"debug_tests={matrix(debug_tests)}")
    print(f"sanitizer_builds={matrix(sanitizer_builds)}")
    print(f"sanitizer_tests={matrix(sanitizer_tests)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
