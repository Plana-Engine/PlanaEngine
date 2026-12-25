"""CI only: the Windows and Linux jobs of one CI run (.github/workflows/ci.yml), by event.

Prints `windows=<json>`, `linux=<json>`, `debug_builds=<json>`, `debug_tests=<json>`, `sanitizer_builds=<json>` and
`sanitizer_tests=<json>` lines for $GITHUB_OUTPUT; each is the matrix of the job of that name. A job that a run does not
need is not in its matrix at all, so no step has to skip itself; a matrix without any job is an empty value, which skips
the whole job.

  pull_request   clang-tidy on Linux, which also compiles every file.
  merge_group    the debug build and all its tests on Windows and Linux, and the changed-line coverage.
  push           main, after the merge: what rarely fails or takes long, so clang-tidy, windows-release (build + tests),
                 the shipping games and the sanitizers. main-health.yml runs failed jobs once more, then reports them.
  dispatch       all of it.
  schedule       all of it, and the Windows tests on a software Vulkan driver, in four parts (`tests with drawing`).

usage: ci_matrix.py <event name>
"""

import json
import sys

LINUX_TIDY_PARTS = 6


def tidy_parts(preset: str, parts: int) -> list[dict]:
    return [
        {"preset": preset, "name": f"clang-tidy {part}/{parts}", "tidy_shard": part, "shards": parts}
        for part in range(1, parts + 1)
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

    windows = []
    linux = []
    debug_builds = []
    debug_tests = []
    sanitizer_builds = []
    sanitizer_tests = []
    if event != "merge_group":
        linux += tidy_parts("headless-debug", LINUX_TIDY_PARTS)
    if before_merge:
        windows.append({"preset": "windows-debug", "name": "build"})
        tidy_caches = [f"tidy-cache-linux-headless-debug-{part}" for part in range(1, LINUX_TIDY_PARTS + 1)]
        debug_builds.append({"preset": "headless-debug", "name": "build", "objects_from": " ".join(tidy_caches)})
        debug_tests += test_shards("headless-debug", 8)
    if after_merge:
        windows += [*tidy_parts("windows-debug", 3), {"preset": "windows-release", "name": "build"}]
        linux.append({"preset": "headless-release", "name": "shipping games"})
        sanitizer_builds += [
            {"preset": "headless-sanitize-address", "name": "build"},
            {"preset": "headless-sanitize-thread", "name": "build"},
        ]
        # The tests start when both builds are done, so ThreadSanitizer (the longer tests) gets enough shards to end
        # with AddressSanitizer.
        sanitizer_tests += test_shards("headless-sanitize-address", 6) + test_shards("headless-sanitize-thread", 5)
    if event == "schedule":
        windows += [
            {**part, "name": f"tests with drawing {part['test_shard']}/4"} for part in test_shards("windows-debug", 4)
        ]

    print(f"windows={matrix(windows)}")
    print(f"linux={matrix(linux)}")
    print(f"debug_builds={matrix(debug_builds)}")
    print(f"debug_tests={matrix(debug_tests)}")
    print(f"sanitizer_builds={matrix(sanitizer_builds)}")
    print(f"sanitizer_tests={matrix(sanitizer_tests)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
