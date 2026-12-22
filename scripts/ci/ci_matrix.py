"""CI only: the Windows and Linux jobs of one CI run (.github/workflows/ci.yml), by event.

Prints `windows=<json>` and `linux=<json>` lines for $GITHUB_OUTPUT; the `windows` and `linux` jobs use them as their
matrix. A job that a run does not need is not in its matrix at all, so no step has to skip itself.

  pull_request   the fast jobs: windows-debug and headless-debug (build + tests, clang-tidy in three parts) and the
                 headless-release shipping games.
  merge_group    everything: the pull request's jobs plus windows-release (build + tests) and the sanitizer test
  dispatch       shards. main only takes changes through the merge queue, so nothing reaches main that this full
  schedule       set has not built and tested.
  push           main: every job that saves a build cache entry, building without tests (the merge queue run already
                 tested this commit). A sanitizer preset saves one entry, so only its first shard runs.

usage: ci_matrix.py <event name>
"""

import json
import sys


def tidy_parts(preset: str) -> list[dict]:
    return [
        {"preset": preset, "name": f"clang-tidy {shard}/3", "tidy_shard": shard, "shards": 3} for shard in (1, 2, 3)
    ]


def test_shards(preset: str, shards: int, first_only: bool) -> list[dict]:
    count = 1 if first_only else shards
    return [
        {"preset": preset, "name": f"tests {shard}/{shards}", "test_shard": shard, "shards": shards}
        for shard in range(1, count + 1)
    ]


def main() -> int:
    event = sys.argv[1]
    full = event != "pull_request"
    push = event == "push"

    windows = [{"preset": "windows-debug", "name": "build"}, *tidy_parts("windows-debug")]
    linux = [
        {"preset": "headless-debug", "name": "build"},
        *tidy_parts("headless-debug"),
        {"preset": "headless-release", "name": "shipping games"},
    ]
    if full:
        windows.append({"preset": "windows-release", "name": "build"})
        linux += test_shards("headless-sanitize-address", 6, first_only=push)
        linux += test_shards("headless-sanitize-thread", 3, first_only=push)

    print(f"windows={json.dumps({'include': windows})}")
    print(f"linux={json.dumps({'include': linux})}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
