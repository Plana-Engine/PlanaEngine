"""Writes the pull request's diff as the changed-line coverage gate counts it, for diff-cover --diff-file.

Two kinds of added lines become context lines (line numbers stay right and diff-cover leaves them out):
moved lines, and GPU-failure returns in engine/rhi and engine/render.

Moved lines:

A file split moves code without changing it; counting those lines as new makes the changed-line coverage gate ask
for tests of code that only changed place (swapchain code, which headless CI never runs). git marks a block of
lines as moved when the same lines are removed in one place and added in another (--color-moved=blocks: blocks of
at least 20 letters or digits, indentation changes allowed). Those added lines become context lines here, so line
numbers stay right and diff-cover leaves them out.

GPU-failure returns: a `return core::Fail(...)` statement (all its lines) in engine/rhi or engine/render runs only
when the Vulkan driver, the GPU or a shader build fails, which no test can cause on CI's software GPU. Its message is
not checked by a test; everything else in those files still counts.

Every other line that is new or edited is still counted.

usage: python3 scripts/ci/coverage_diff.py <base commit> <output diff file>
"""

import subprocess
import sys

MOVED_COLOR = "\x1b[33m"  # color.diff.newMoved below
GPU_FAILURE_DIRECTORIES = ("engine/rhi/", "engine/render/")
GPU_FAILURE_START = "return core::Fail("


def git_diff(base: str, colored: bool) -> list[str]:
    command = ["git"]
    if colored:
        command += ["-c", "color.diff.new=green"]
        for key in ("newMoved", "newMovedAlternative", "newMovedDimmed", "newMovedAlternativeDimmed"):
            command += ["-c", f"color.diff.{key}=yellow"]
    # --histogram pairs unchanged lines by the rare ones, so a short line like "}" is not paired in place in the
    # middle of a moved block, which split the block below git's 20-letter minimum and counted its rest as new.
    command += ["diff", "--no-ext-diff", "--no-renames", "--histogram"]
    if colored:
        command += ["--color=always", "--color-moved=blocks", "--color-moved-ws=allow-indentation-change"]
    else:
        command += ["--no-color"]
    command.append(f"{base}...HEAD")
    output = subprocess.run(command, check=True, capture_output=True, text=True, encoding="utf-8").stdout
    return output.split("\n")


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    base, output_path = sys.argv[1], sys.argv[2]
    plain = git_diff(base, colored=False)
    colored = git_diff(base, colored=True)
    if len(plain) != len(colored):
        print("coverage_diff: plain and colored diffs differ in length", file=sys.stderr)
        return 1
    moved = 0
    gpu_failures = 0
    result = []
    in_hunk = False
    gpu_failure_file = False
    in_gpu_failure = False
    for plain_line, colored_line in zip(plain, colored, strict=True):
        if plain_line.startswith("diff --git"):
            in_hunk = False
            in_gpu_failure = False
            gpu_failure_file = plain_line.split(" b/", 1)[-1].startswith(GPU_FAILURE_DIRECTORIES)
        elif plain_line.startswith("@@"):
            in_hunk = True
            in_gpu_failure = False
        elif in_hunk and plain_line.startswith("+") and colored_line.startswith(MOVED_COLOR):
            plain_line = " " + plain_line[1:]
            moved += 1
        elif in_hunk and plain_line.startswith("+") and gpu_failure_file:
            code = plain_line[1:].strip()
            if in_gpu_failure or code.startswith(GPU_FAILURE_START):
                in_gpu_failure = True
                plain_line = " " + plain_line[1:]
                gpu_failures += 1
        if plain_line.endswith(";") and not plain_line.startswith("-"):
            in_gpu_failure = False
        result.append(plain_line)
    with open(output_path, "w", encoding="utf-8", newline="\n") as output:
        output.write("\n".join(result))
    print(f"coverage_diff: {moved} moved lines left out of the changed-line count")
    print(f"coverage_diff: {gpu_failures} GPU-failure return lines in engine/rhi and engine/render left out")
    return 0


if __name__ == "__main__":
    sys.exit(main())
