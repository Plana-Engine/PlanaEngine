#!/usr/bin/env python3
"""Lists leftovers (git worktrees, build/ and scratch/) with sizes (AGENTS.md rule `workflow`). Listing never deletes
them: the person checks the list and removes what they want by hand (`git worktree remove <path>` for worktrees).
Two options delete, and print each removed path:
  - --remove-finished-worktrees removes finished worktrees and their local branches: only worktrees on a branch
    pushed as origin/<same name> that is merged into origin/main or whose upstream is gone after `git fetch --prune`
    (squash-merged PR), with no uncommitted or untracked files. Links inside (content/local junctions) are unlinked
    first, so their targets stay. Detached worktrees, branches never pushed (local experiments), build folders,
    scratch/, downloads/ and content/local/ are never touched. Claude Code sessions run it at start (SessionStart
    hook in .claude/settings.json).
  - --remove-empty-dirs: empty folders in the repository's own trees hold nothing, so they are removed directly
    (bottom-up, so nested empty folders go too).

Leftovers are:
  - git worktrees wherever they are (../PlanaEngine.worktrees/<name>/, or build/ for older ones) whose branch is merged
    into origin/main, whose upstream branch is gone (squash-merged or closed PR after `git fetch --prune`), or that
    are detached; a worktree with uncommitted changes is always kept
  - build folders (a CMakeCache.txt inside) not touched for --build-days days (default 14), including folders of
    presets that no longer exist
  - outputs in scratch/ (captures, lookdev, video, logs, ...; one level down in each folder) older than --output-days
    days (default 7)
Never touched: build/check_tools/ (pinned check tools) and anything else under build/, which is listed as
"not managed" so it stays visible. build/ holds builds only (preset folders, check_tools); worktrees go next to the
repository; outputs go to the gitignored scratch/ at the repository root, which may be emptied at any time.

  python scripts/clean_build.py               # list leftovers and kept items, with sizes
  python scripts/clean_build.py --warn        # one warning line when leftovers pile up (launcher, pre_pr_check)
  python scripts/clean_build.py --remove-finished-worktrees   # remove merged worktrees and their branches
  python scripts/clean_build.py --remove-empty-dirs   # remove empty folders outside .git and git-ignored folders

--remove-empty-dirs never enters .git, folders git ignores (build/, scratch/, downloads/, vcpkg_installed/,
content/local/, content/cooked/, ...) or nested repositories: there empty folders are places tools make on purpose
and would make again.
"""

import argparse
import os
import subprocess
import sys
import time

sys.dont_write_bytecode = True

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
KEEP_FOLDERS = ("check_tools",)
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


def path_key(path: str) -> str:
    """Comparable form of a path: git prints long Windows paths, while temp folders can come as 8.3 short names."""
    return os.path.normcase(os.path.realpath(path))


def git(*args: str, cwd: str | None = None) -> str:
    result = subprocess.run(["git", *args], cwd=cwd or REPO_ROOT, capture_output=True, text=True, check=False)
    return result.stdout if result.returncode == 0 else ""


def worktrees() -> list[dict]:
    """Every linked worktree (not the main checkout, not this checkout), with branch and whether it is a leftover."""
    listed: list[dict] = []
    entry: dict = {}
    for line in git("worktree", "list", "--porcelain").splitlines() + [""]:
        if line.startswith("worktree "):
            entry = {"path": os.path.normpath(line[len("worktree ") :]), "branch": None}
        elif line.startswith("branch refs/heads/"):
            entry["branch"] = line[len("branch refs/heads/") :]
        elif not line and entry:
            listed.append(entry)
            entry = {}
    # git lists the main checkout first.
    found = [tree for tree in listed[1:] if path_key(tree["path"]) != path_key(REPO_ROOT)]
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


def ignored_folders(repo_root: str) -> set[str]:
    """path_key of every folder git ignores (collapsed: an ignored folder's children are not listed)."""
    output = git("ls-files", "--others", "--ignored", "--exclude-standard", "--directory", "-z", cwd=repo_root)
    return {path_key(os.path.join(repo_root, entry.rstrip("/"))) for entry in output.split("\0") if entry.endswith("/")}


def remove_empty_dirs(repo_root: str) -> list[str]:
    """Removes empty folders under repo_root, deepest first, and returns their paths. Skips .git, git-ignored
    folders, nested repositories and symlinks; the root itself is never removed."""
    skipped = ignored_folders(repo_root)
    removed: list[str] = []

    def visit(folder: str) -> bool:
        """True when folder is empty after its empty subfolders are removed."""
        try:
            names = os.listdir(folder)
        except OSError:
            return False
        empty = True
        for name in names:
            path = os.path.join(folder, name)
            if (
                name == ".git"
                or os.path.islink(path)
                or not os.path.isdir(path)
                or path_key(path) in skipped
                or os.path.exists(os.path.join(path, ".git"))
            ):
                empty = False
                continue
            if visit(path):
                try:
                    os.rmdir(path)
                    removed.append(path)
                    continue
                except OSError:
                    pass
            empty = False
        return empty

    visit(repo_root)
    return removed


def unlink_links(folder: str) -> int:
    """Removes every symlink and junction under folder (the link only, never its target) and returns the size of the
    remaining files, so deleting folder afterwards cannot reach outside it."""
    total = 0
    pending = [folder]
    while pending:
        current = pending.pop()
        try:
            entries = list(os.scandir(current))
        except OSError:
            continue
        for entry in entries:
            try:
                if entry.is_symlink() or getattr(entry, "is_junction", lambda: False)():
                    try:
                        os.unlink(entry.path)
                    except OSError:
                        os.rmdir(entry.path)
                elif entry.is_dir(follow_symlinks=False):
                    pending.append(entry.path)
                else:
                    total += entry.stat(follow_symlinks=False).st_size
            except OSError:
                pass
    return total


def remove_finished_worktrees() -> tuple[list[dict], list[dict]]:
    """(removed, failed): finished worktrees on a branch (merged or upstream gone), clean, removed with their branch."""
    git("fetch", "--prune", "--quiet", "origin")  # marks squash-merged branches [gone]; fails quietly offline
    removed: list[dict] = []
    failed: list[dict] = []
    for tree in worktrees():
        if tree["branch"] is None or tree["dirty"] or not tree["reason"] or not os.path.isdir(tree["path"]):
            continue
        # Only pushed work: a fresh branch cut from main (tracking origin/main or nothing) also looks merged.
        upstream = git("for-each-ref", "--format=%(upstream:short)", f"refs/heads/{tree['branch']}").strip()
        if upstream != f"origin/{tree['branch']}":
            continue
        size = unlink_links(tree["path"])
        result = subprocess.run(
            ["git", "worktree", "remove", tree["path"]], cwd=REPO_ROOT, capture_output=True, text=True, check=False
        )
        if result.returncode != 0:
            failed.append({**tree, "error": result.stderr.strip()})
            continue
        git("branch", "-D", tree["branch"])
        removed.append({**tree, "size": size})
    git("worktree", "prune")
    return removed, failed


def collect_scratch(scratch_directory: str, output_days: float, now: float) -> list[dict]:
    """Outputs in scratch/ older than output_days: top-level files, and the entries inside each top-level folder."""
    old: list[dict] = []
    if not os.path.isdir(scratch_directory):
        return old
    entries: list[str] = []
    for name in sorted(os.listdir(scratch_directory)):
        path = os.path.join(scratch_directory, name)
        if os.path.isdir(path) and not os.path.islink(path):
            entries.extend(os.path.join(path, child) for child in sorted(os.listdir(path)))
        else:
            entries.append(path)
    for path in entries:
        age_days = (now - newest_time(path)) / DAY_SEC
        if age_days > output_days:
            old.append({"path": path, "size": folder_size(path), "reason": f"output, {age_days:.0f} days old"})
    return old


def collect(
    build_directory: str, scratch_directory: str, build_days: float, output_days: float, now: float
) -> tuple[list[dict], list[dict]]:
    """(leftovers, kept): each item has path, size and a reason."""
    leftovers: list[dict] = collect_scratch(scratch_directory, output_days, now)
    kept: list[dict] = []
    trees = worktrees()
    tree_paths = {path_key(t["path"]) for t in trees}
    for tree in trees:
        item = {"path": tree["path"], "size": folder_size(tree["path"]), "worktree": True}
        if tree["dirty"]:
            kept.append({**item, "reason": "worktree with uncommitted changes"})
        elif tree["reason"]:
            leftovers.append({**item, "reason": f"worktree, {tree['reason']}"})
        else:
            kept.append({**item, "reason": f"worktree in use ({tree['branch']})"})
    if not os.path.isdir(build_directory):
        return leftovers, kept
    for name in sorted(os.listdir(build_directory)):
        path = os.path.join(build_directory, name)
        if path_key(path) in tree_paths:
            continue
        if name in KEEP_FOLDERS:
            kept.append({"path": path, "size": folder_size(path), "reason": "kept (scripts read it)"})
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


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--warn", action="store_true", help="print one warning line when leftovers pile up")
    parser.add_argument(
        "--remove-finished-worktrees",
        action="store_true",
        help="remove clean worktrees whose branch is merged or whose upstream is gone, with their branches",
    )
    parser.add_argument(
        "--remove-empty-dirs", action="store_true", help="remove empty folders outside .git and git-ignored folders"
    )
    parser.add_argument("--build-days", type=float, default=14.0)
    parser.add_argument("--output-days", type=float, default=7.0)
    parser.add_argument("--build-dir", default=os.path.join(REPO_ROOT, "build"))
    parser.add_argument("--scratch-dir", default=os.path.join(REPO_ROOT, "scratch"))
    args = parser.parse_args(argv)

    if args.remove_finished_worktrees:
        removed, failed = remove_finished_worktrees()
        for tree in removed:
            print(f"Removed worktree {tree['path']} and branch {tree['branch']} ({format_size(tree['size'])}).")
        for tree in failed:
            print(f"Kept worktree {tree['path']}: git worktree remove failed: {tree['error']}")
        if removed:
            print(f"Freed {format_size(sum(tree['size'] for tree in removed))}.")
        return 0

    if args.remove_empty_dirs:
        removed = remove_empty_dirs(REPO_ROOT)
        print(f"Removed {len(removed)} empty folders:" if removed else "No empty folders.")
        for path in removed:
            print(f"  {os.path.relpath(path, REPO_ROOT)}")
        return 0

    build_directory = os.path.abspath(args.build_dir)
    leftovers, kept = collect(
        build_directory, os.path.abspath(args.scratch_dir), args.build_days, args.output_days, time.time()
    )
    total = sum(item["size"] for item in leftovers)
    stale_trees = sum(1 for item in leftovers if item.get("worktree"))

    if args.warn:
        if stale_trees or total >= WARN_BYTES:
            print(
                f"worktrees, build/ and scratch/ have {format_size(total)} of leftovers "
                f"({stale_trees} finished worktrees); run: python scripts/clean_build.py"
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
    if leftovers:
        print("Check the list and remove what you no longer need by hand (git worktree remove <path> for worktrees).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
