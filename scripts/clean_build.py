#!/usr/bin/env python3
"""Lists, and with --delete removes, leftovers under build/ (AGENTS.md rule `workflow`).

Leftovers are:
  - worktrees under build/ whose branch is merged into origin/main, whose upstream branch is gone (squash-merged or
    closed PR after `git fetch --prune`), or that are detached; a worktree with uncommitted changes is never removed
  - build folders (a CMakeCache.txt inside) not touched for --build-days days (default 14), including folders of
    presets that no longer exist
  - files and folders in the capture outputs (captures/, lookdev/, video/) older than --output-days days (default 7)
Never touched: mocap_downloads/ (source motion files scripts read again), quick_check/ (cloud check tools) and
anything else under build/, which is listed as "not managed" so it stays visible.

  python scripts/clean_build.py               # list what would be removed, with sizes
  python scripts/clean_build.py --delete      # remove it
  python scripts/clean_build.py --warn        # one warning line when leftovers pile up (launcher, quick_check)
"""

import argparse
import os
import shutil
import stat
import subprocess
import sys
import time

sys.dont_write_bytecode = True

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
OUTPUT_FOLDERS = ("captures", "lookdev", "video")
KEEP_FOLDERS = ("mocap_downloads", "quick_check")
WARN_BYTES = 5 * 1024**3
DAY_SEC = 24 * 3600


def folder_size(path: str) -> int:
    if os.path.isfile(path) or os.path.islink(path):
        return os.lstat(path).st_size
    total = 0
    for root, _, files in os.walk(path):
        for name in files:
            try:
                total += os.lstat(os.path.join(root, name)).st_size
            except OSError:
                pass
    return total


def newest_time(path: str) -> float:
    """Latest modification time of path or anything directly in it (cheap: build folders touch their top files)."""
    newest = os.lstat(path).st_mtime
    if os.path.isdir(path):
        for name in os.listdir(path):
            try:
                newest = max(newest, os.lstat(os.path.join(path, name)).st_mtime)
            except OSError:
                pass
    return newest


def format_size(size: int) -> str:
    if size >= 1024**3:
        return f"{size / 1024**3:.1f} GB"
    return f"{size / 1024**2:.0f} MB"


def git(*args: str, cwd: str | None = None) -> str:
    result = subprocess.run(["git", *args], cwd=cwd or REPO_ROOT, capture_output=True, text=True, check=False)
    return result.stdout if result.returncode == 0 else ""


def worktrees(build_dir: str) -> list[dict]:
    """Worktrees whose folder is under build/, with branch and whether they are leftovers."""
    found: list[dict] = []
    entry: dict = {}
    for line in git("worktree", "list", "--porcelain").splitlines() + [""]:
        if line.startswith("worktree "):
            entry = {"path": os.path.normpath(line[len("worktree ") :]), "branch": None}
        elif line.startswith("branch refs/heads/"):
            entry["branch"] = line[len("branch refs/heads/") :]
        elif not line and entry:
            if os.path.normcase(entry["path"]).startswith(os.path.normcase(build_dir) + os.sep):
                found.append(entry)
            entry = {}
    main_ref = "origin/main" if git("rev-parse", "--verify", "--quiet", "origin/main") else "main"
    for tree in found:
        branch = tree["branch"]
        tree["dirty"] = (
            bool(git("status", "--porcelain", cwd=tree["path"]).strip()) if os.path.isdir(tree["path"]) else False
        )
        if branch is None:
            tree["reason"] = "detached"
        elif (
            subprocess.run(
                ["git", "merge-base", "--is-ancestor", branch, main_ref], cwd=REPO_ROOT, capture_output=True
            ).returncode
            == 0
        ):
            tree["reason"] = f"merged into {main_ref}"
        elif "[gone]" in git("for-each-ref", "--format=%(upstream:track)", f"refs/heads/{branch}"):
            tree["reason"] = "upstream branch gone"
        else:
            tree["reason"] = None
    return found


def collect(build_dir: str, build_days: float, output_days: float, now: float) -> tuple[list[dict], list[dict]]:
    """(leftovers, kept): each item has path, size and a reason."""
    leftovers: list[dict] = []
    kept: list[dict] = []
    if not os.path.isdir(build_dir):
        return leftovers, kept
    trees = worktrees(build_dir)
    tree_paths = {os.path.normcase(t["path"]) for t in trees}
    for tree in trees:
        item = {"path": tree["path"], "size": folder_size(tree["path"]), "worktree": True}
        if tree["dirty"]:
            kept.append({**item, "reason": "worktree with uncommitted changes"})
        elif tree["reason"]:
            leftovers.append({**item, "reason": f"worktree, {tree['reason']}"})
        else:
            kept.append({**item, "reason": f"worktree in use ({tree['branch']})"})
    for name in sorted(os.listdir(build_dir)):
        path = os.path.join(build_dir, name)
        if os.path.normcase(path) in tree_paths:
            continue
        if name in KEEP_FOLDERS:
            kept.append({"path": path, "size": folder_size(path), "reason": "kept (scripts read it)"})
        elif name in OUTPUT_FOLDERS and os.path.isdir(path):
            for child in sorted(os.listdir(path)):
                child_path = os.path.join(path, child)
                age_days = (now - newest_time(child_path)) / DAY_SEC
                if age_days > output_days:
                    leftovers.append(
                        {
                            "path": child_path,
                            "size": folder_size(child_path),
                            "reason": f"output, {age_days:.0f} days old",
                        }
                    )
        elif os.path.isdir(path) and os.path.isfile(os.path.join(path, "CMakeCache.txt")):
            age_days = (now - newest_time(path)) / DAY_SEC
            item = {"path": path, "size": folder_size(path)}
            if age_days > build_days:
                leftovers.append({**item, "reason": f"build folder unused for {age_days:.0f} days"})
            else:
                kept.append({**item, "reason": "build folder in use"})
        else:
            kept.append({"path": path, "size": folder_size(path), "reason": "not managed by this script"})
    return leftovers, kept


def remove(item: dict) -> None:
    if item.get("worktree"):
        subprocess.run(["git", "worktree", "remove", "--force", item["path"]], cwd=REPO_ROOT, check=True)
        return

    def make_writable(function, path, _):
        os.chmod(path, stat.S_IWRITE)
        function(path)

    if os.path.isdir(item["path"]) and not os.path.islink(item["path"]):
        shutil.rmtree(item["path"], onerror=make_writable)
    else:
        os.remove(item["path"])


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--delete", action="store_true", help="remove the leftovers")
    parser.add_argument("--warn", action="store_true", help="print one warning line when leftovers pile up")
    parser.add_argument("--build-days", type=float, default=14.0)
    parser.add_argument("--output-days", type=float, default=7.0)
    parser.add_argument("--build-dir", default=os.path.join(REPO_ROOT, "build"))
    args = parser.parse_args(argv)

    build_dir = os.path.abspath(args.build_dir)
    leftovers, kept = collect(build_dir, args.build_days, args.output_days, time.time())
    total = sum(item["size"] for item in leftovers)
    stale_trees = sum(1 for item in leftovers if item.get("worktree"))

    if args.warn:
        if stale_trees or total >= WARN_BYTES:
            print(
                f"build/ has {format_size(total)} of leftovers ({stale_trees} finished worktrees); "
                "run: python scripts/clean_build.py"
            )
        return 0

    relative = lambda path: os.path.relpath(path, REPO_ROOT)  # noqa: E731
    print(f"Leftovers ({format_size(total)}):" if leftovers else "No leftovers.")
    for item in leftovers:
        print(f"  {format_size(item['size']):>9}  {relative(item['path'])}  ({item['reason']})")
    if kept:
        print("Kept:")
        for item in kept:
            print(f"  {format_size(item['size']):>9}  {relative(item['path'])}  ({item['reason']})")
    if not args.delete:
        if leftovers:
            print("Run with --delete to remove the leftovers.")
        return 0
    for item in leftovers:
        remove(item)
    git("worktree", "prune")
    print(f"Removed {len(leftovers)} items ({format_size(total)}).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
