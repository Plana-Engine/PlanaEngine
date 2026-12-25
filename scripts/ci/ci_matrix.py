"""CI only: the Windows and Linux jobs of one CI run (.github/workflows/ci.yml), by event.

Prints `windows=<json>`, `linux=<json>`, `debug_builds=<json>`, `debug_tests=<json>`, `sanitizer_builds=<json>` and
`sanitizer_tests=<json>` lines for $GITHUB_OUTPUT; each is the matrix of the job of that name. A job that a run does not
need is not in its matrix at all, so no step has to skip itself; a matrix without any job is an empty value, which skips
the whole job.

  pull_request   the fast jobs: windows-debug and headless-debug (build + tests, clang-tidy in three parts) and the
                 headless-release shipping games.
  merge_group    everything: the pull request's jobs plus windows-release (build + tests) and the sanitizers
  dispatch       (one build each, tested in shards). main only takes changes through the merge queue, so nothing
  schedule       reaches main that this full set has not built and tested.
  push           main: every job that saves a build cache entry, building without tests (the merge queue run already
                 tested this commit).
  schedule       also runs the Windows tests on a software Vulkan driver, in four parts (`tests with drawing`).

usage: ci_matrix.py <event name>
"""

import json
import sys


def tidy_parts(preset: str) -> list[dict]:
    return [
        {"preset": preset, "name": f"clang-tidy {shard}/3", "tidy_shard": shard, "shards": 3} for shard in (1, 2, 3)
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
    full = event != "pull_request"

    windows = [{"preset": "windows-debug", "name": "build"}, *tidy_parts("windows-debug")]
    linux = [
        *tidy_parts("headless-debug"),
        {"preset": "headless-release", "name": "shipping games"},
    ]
    if full:
        windows.append({"preset": "windows-release", "name": "build"})

    if event == "schedule":
        windows += [
            {**part, "name": f"tests with drawing {part['test_shard']}/4"} for part in test_shards("windows-debug", 4)
        ]

    debug_builds = [{"preset": "headless-debug", "name": "build"}]
    debug_tests = [] if event == "push" else test_shards("headless-debug", 6)

    sanitizer_builds = []
    sanitizer_tests = []
    if full:
        sanitizer_builds = [
            {"preset": "headless-sanitize-address", "name": "build"},
            {"preset": "headless-sanitize-thread", "name": "build"},
        ]
    if full and event != "push":
        # The tests start when both builds are done, so ThreadSanitizer (the longer tests) gets enough shards to end
        # with AddressSanitizer.
        sanitizer_tests = test_shards("headless-sanitize-address", 6) + test_shards("headless-sanitize-thread", 5)

    print(f"windows={matrix(windows)}")
    print(f"linux={matrix(linux)}")
    print(f"debug_builds={matrix(debug_builds)}")
    print(f"debug_tests={matrix(debug_tests)}")
    print(f"sanitizer_builds={matrix(sanitizer_builds)}")
    print(f"sanitizer_tests={matrix(sanitizer_tests)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
