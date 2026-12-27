"""Writes the pull request's diff as the changed-line coverage gate counts it, for diff-cover --diff-file.

A file split moves code without changing it; counting those lines as new makes the changed-line coverage gate ask
for tests of code that only changed place (swapchain code, which headless CI never runs). git marks a block of
lines as moved when the same lines are removed in one place and added in another (--color-moved=blocks: blocks of
at least 20 letters or digits, indentation changes allowed). Those added lines become context lines here, so line
numbers stay right and diff-cover leaves them out.

Calls of the log macros become context lines too: most log lines sit on error paths that tests cannot reach (a Vulkan
call that fails), and they hold no logic.

Every other line that is new or edited is still counted.

usage: python3 scripts/ci/coverage_diff.py <base commit> <output diff file>
"""

import re
import subprocess
import sys

MOVED_COLOR = "\x1b[33m"  # color.diff.newMoved below
LOG_CALL = re.compile(r"\s*log::(error|warn|info|debug|trace)!\(")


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
    left_out = 0
    in_log_call = False
    result = []
    in_hunk = False
    for plain_line, colored_line in zip(plain, colored, strict=True):
        if plain_line.startswith("diff --git"):
            in_hunk = False
        elif plain_line.startswith("@@"):
            in_hunk = True
        elif in_hunk and plain_line.startswith("+"):
            in_log_call = in_log_call or LOG_CALL.match(plain_line, 1) is not None
            if in_log_call or colored_line.startswith(MOVED_COLOR):
                in_log_call = in_log_call and not plain_line.endswith((");", "),", ")"))
                plain_line = " " + plain_line[1:]
                left_out += 1
        else:
            in_log_call = False
        result.append(plain_line)
    with open(output_path, "w", encoding="utf-8", newline="\n") as output:
        output.write("\n".join(result))
    print(f"coverage_diff: {left_out} moved and logging lines left out of the changed-line count")
    return 0


if __name__ == "__main__":
    sys.exit(main())
