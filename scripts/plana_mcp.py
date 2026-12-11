#!/usr/bin/env python3
"""The engine's MCP server for agent sessions opened in this repository outside DevTools (.mcp.json for Claude Code,
.gemini/settings.json, .codex/config.toml). It runs `plana --mcp --connect-running`: tool calls go to the newest
engine or game running in a window on this machine, found again after it restarts; with none running a call says how
to start one.

The executable is the newest build/<preset>/bin/plana of this checkout, else of the main checkout (a fresh worktree
has no build). It runs from a copy next to it (plana_mcp_bridge), so an open session never locks plana.exe and a
build can still relink it; the copy is refreshed when plana is newer and no session holds the old copy.

    python -B scripts/plana_mcp.py      # speaks MCP on stdin/stdout; agents start it, people do not
"""

import os
import shutil
import subprocess
import sys

sys.dont_write_bytecode = True
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
EXECUTABLE_SUFFIX = ".exe" if os.name == "nt" else ""
BRIDGE_NAME = "plana_mcp_bridge" + EXECUTABLE_SUFFIX


def find_main_checkout(checkout):
    """Returns the main checkout of a git worktree (the checkout itself when it is the main one), or None."""
    result = subprocess.run(
        ["git", "rev-parse", "--path-format=absolute", "--git-common-dir"],
        cwd=checkout,
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode != 0:
        return None
    return os.path.dirname(os.path.normpath(result.stdout.strip()))


def find_newest_executable(checkouts):
    """Returns the newest build/<preset>/bin/plana of the first checkout that has one, or None."""
    for checkout in checkouts:
        build_directory = os.path.join(checkout, "build")
        if not os.path.isdir(build_directory):
            continue
        candidates = [
            os.path.join(build_directory, preset, "bin", "plana" + EXECUTABLE_SUFFIX)
            for preset in os.listdir(build_directory)
        ]
        found = [path for path in candidates if os.path.isfile(path)]
        if found:
            return max(found, key=os.path.getmtime)
    return None


def stage_bridge(executable):
    """Returns the copy of executable the bridge runs, refreshed when executable is newer and the copy is free."""
    bridge = os.path.join(os.path.dirname(executable), BRIDGE_NAME)
    if not os.path.isfile(bridge) or os.path.getmtime(bridge) < os.path.getmtime(executable):
        try:
            shutil.copy2(executable, bridge)
        except OSError:
            # Another session runs the old copy (Windows locks it); it still bridges, only its tool list may lag.
            if not os.path.isfile(bridge):
                raise
    return bridge


def main():
    checkouts = [ROOT]
    main_checkout = find_main_checkout(ROOT)
    if main_checkout is not None and os.path.normcase(main_checkout) != os.path.normcase(ROOT):
        checkouts.append(main_checkout)
    executable = find_newest_executable(checkouts)
    if executable is None:
        print(
            "plana_mcp: no build/<preset>/bin/plana" + EXECUTABLE_SUFFIX + " in " + " or ".join(checkouts) + "; build "
            "one first (scripts/build.ps1 -Preset windows-debug -SkipTests, Linux: scripts/build.sh)",
            file=sys.stderr,
        )
        return 1
    return subprocess.call([stage_bridge(executable), "--mcp", "--connect-running"])


if __name__ == "__main__":
    sys.exit(main())
