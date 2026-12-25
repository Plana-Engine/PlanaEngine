#!/usr/bin/env python3
"""Lists leftovers (git worktrees, build/ and scratch/) with sizes (AGENTS.md rule `workflow`). Listing never deletes
them: the person checks the list and removes what they want by hand (`git worktree remove <path>` for worktrees).
Two options delete, and print each removed path:
  - --remove-finished-worktrees removes finished worktrees and their local branches: only worktrees on a branch
    pushed as origin/<same name> that is merged into origin/main or whose upstream is gone after `git fetch --prune`
    (squash-merged PR), with no uncommitted or untracked files and no commit that was never pushed (such a worktree
    is kept and printed). A worktree with files of its own in downloads/ or content/local/, which git ignores, is
    kept and printed too; its build/ and scratch/ go with it. Links inside (content/local junctions) are unlinked
    first, so their targets stay. Detached worktrees, branches never pushed (local experiments) and this checkout's
    build folders, scratch/, downloads/ and content/local/ are never touched. Claude Code sessions run it at start
    (SessionStart hook in .claude/settings.json).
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
Never touched: build/check_tools/ (pinned check tools), build/compiler_cache/ (cmake/CompilerCache.cmake; ccache keeps
it under its own size limit) and anything else under build/, which is listed as "not managed" so it stays visible.
build/ holds builds only (preset folders, check_tools, compiler_cache); worktrees go next to the repository; outputs go
to the gitignored scratch/ at the repository root, which may be emptied at any time.

  python scripts/dev/clean_build.py               # list leftovers and kept items, with sizes
  python scripts/dev/clean_build.py --warn        # one warning line when leftovers pile up (launcher, pre_pr_check)
  python scripts/dev/clean_build.py --remove-finished-worktrees   # remove merged worktrees and their branches
  python scripts/dev/clean_build.py --remove-empty-dirs   # remove empty folders outside .git and git-ignored folders

--remove-empty-dirs never enters .git, folders git ignores (build/, scratch/, downloads/, vcpkg_installed/,
content/local/, content/cooked/, ...) or nested repositories: there empty folders are places tools make on purpose
and would make again.
"""

import argparse
import glob
import os
import subprocess
import sys
import time
from collections.abc import Iterator

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
KEEP_FOLDERS = ("check_tools", "compiler_cache")
# Git-ignored folders that hold files made by a person or an agent, which nothing makes again.
LOCAL_ONLY_FOLDERS = ("downloads", "content/local", "games/*/content/local")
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


def is_ancestor(commit: str, of: str) -> bool:
    command = ["git", "merge-base", "--is-ancestor", commit, of]
    return subprocess.run(command, cwd=REPO_ROOT, capture_output=True, check=False).returncode == 0


def leftover_reason(branch: str | None, main_ref: str) -> str | None:
    """Why a worktree on this branch is a leftover, or None when it is in use."""
    if branch is None:
        return "detached"
    if is_ancestor(branch, main_ref):
        return f"merged into {main_ref}"
    if "[gone]" in git("for-each-ref", "--format=%(upstream:track)", f"refs/heads/{branch}"):
        return "upstream branch gone"
    return None


def worktrees() -> list[dict]:
    """Every linked worktree (not the main checkout, not this checkout), with branch and whether it is a leftover."""
    main_ref = "origin/main" if git("rev-parse", "--verify", "--quiet", "origin/main") else "main"
    found: list[dict] = []
    entries = git("worktree", "list", "--porcelain").strip().split("\n\n")
    for entry in entries[1:]:
        fields = dict(line.partition(" ")[::2] for line in entry.splitlines())
        path = os.path.normpath(fields["worktree"])
        if path_key(path) == path_key(REPO_ROOT):
            continue
        branch = fields["branch"].removeprefix("refs/heads/") if "branch" in fields else None
        found.append(
            {
                "path": path,
                "branch": branch,
                "dirty": os.path.isdir(path) and bool(git("status", "--porcelain", cwd=path).strip()),
                "reason": leftover_reason(branch, main_ref),
            }
        )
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


def is_link(path: str | os.DirEntry) -> bool:
    """A symlink or a Windows junction (Python knows junctions from 3.12 on)."""
    return os.path.islink(path) or getattr(os.path, "isjunction", lambda _: False)(path)


def files_and_links(folder: str) -> Iterator[os.DirEntry]:
    """Every file, symlink and junction under folder, never what is behind a link."""
    pending = [folder]
    while pending:
        current = pending.pop()
        try:
            entries = list(os.scandir(current))
        except OSError:
            continue
        for entry in entries:
            if not is_link(entry) and entry.is_dir(follow_symlinks=False):
                pending.append(entry.path)
            else:
                yield entry


def unlink_links(folder: str) -> int:
    """Removes every symlink and junction under folder (the link only, never its target) and returns the size of the
    remaining files, so deleting folder afterwards cannot reach outside it."""
    total = 0
    for entry in files_and_links(folder):
        try:
            if is_link(entry):
                try:
                    os.unlink(entry.path)
                except OSError:
                    os.rmdir(entry.path)
            else:
                total += entry.stat(follow_symlinks=False).st_size
        except OSError:
            pass
    return total


def local_only_error(tree: str) -> str | None:
    """Why a worktree must stay: git ignores these files, so removing it would lose the only copy."""
    for pattern in LOCAL_ONLY_FOLDERS:
        for folder in glob.glob(os.path.join(tree, pattern)):
            own_files = [] if is_link(folder) else [e.path for e in files_and_links(folder) if not is_link(e)]
            if own_files:
                return f"{os.path.relpath(own_files[0], tree)} is in no commit; move it or remove the worktree by hand"
    return None


def pushed_commits() -> list[str]:
    """Commits origin holds now: branch tips and the last pushed commit of every pull request. GitHub keeps
    refs/pull/<number>/head after a squash merge deletes the branch. Empty offline."""
    return [line.split()[0] for line in git("ls-remote", "origin", "refs/heads/*", "refs/pull/*/head").splitlines()]


def unpushed_error(branch: str, pushed: list[str]) -> str | None:
    """Why branch must stay: it has commits origin does not hold, or git could not tell. None when all are pushed."""
    tip = git("rev-parse", "--verify", f"refs/heads/{branch}").strip()
    if not tip:
        return f"cannot read branch {branch}"
    # --ignore-missing: commits of other people's pull requests are not in this clone.
    result = subprocess.run(
        ["git", "rev-list", "--count", "--ignore-missing", "--stdin", tip, "--not", "--remotes=origin"],
        input="".join(f"^{commit}\n" for commit in pushed),
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode != 0:
        return f"cannot tell whether {branch} is pushed: {result.stderr.strip()}"
    count = int(result.stdout)
    return f"{branch} has {count} commits not found on origin; push them or remove it by hand" if count else None


def remove_finished_worktrees() -> tuple[list[dict], list[dict]]:
    """(removed, kept): finished worktrees on a branch (merged or upstream gone), clean, fully pushed and without
    local-only files, are removed with their branch; kept ones carry an error that says why they stay."""
    git("fetch", "--prune", "--quiet", "origin")  # marks squash-merged branches [gone]; fails quietly offline
    pushed = pushed_commits()
    removed: list[dict] = []
    kept: list[dict] = []
    for tree in worktrees():
        if tree["branch"] is None or tree["dirty"] or not tree["reason"] or not os.path.isdir(tree["path"]):
            continue
        upstream = git("for-each-ref", "--format=%(upstream:short)", f"refs/heads/{tree['branch']}").strip()
        if upstream != f"origin/{tree['branch']}":
            continue
        error = unpushed_error(tree["branch"], pushed) or local_only_error(tree["path"])
        if error:
            kept.append({**tree, "error": error})
            continue
        size = unlink_links(tree["path"])
        result = subprocess.run(
            ["git", "worktree", "remove", tree["path"]], cwd=REPO_ROOT, capture_output=True, text=True, check=False
        )
        if result.returncode != 0:
            kept.append({**tree, "error": f"git worktree remove failed: {result.stderr.strip()}"})
            continue
        git("branch", "-D", tree["branch"])
        removed.append({**tree, "size": size})
    git("worktree", "prune")
    return removed, kept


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


def total_size(items: list[dict]) -> int:
    return sum(item["size"] for item in items)


def report_finished_worktrees(removed: list[dict], kept: list[dict]) -> None:
    for tree in removed:
        print(f"Removed worktree {tree['path']} and branch {tree['branch']} ({format_size(tree['size'])}).")
    for tree in kept:
        print(f"Kept worktree {tree['path']}: {tree['error']}")
    if removed:
        print(f"Freed {format_size(total_size(removed))}.")


def report_removed_folders(removed: list[str]) -> None:
    print(f"Removed {len(removed)} empty folders:" if removed else "No empty folders.")
    for path in removed:
        print(f"  {os.path.relpath(path, REPO_ROOT)}")


def warn_about_leftovers(leftovers: list[dict]) -> None:
    total = total_size(leftovers)
    stale_trees = sum(1 for item in leftovers if item.get("worktree"))
    if stale_trees or total >= WARN_BYTES:
        print(
            f"worktrees, build/ and scratch/ have {format_size(total)} of leftovers "
            f"({stale_trees} finished worktrees); run: python scripts/dev/clean_build.py"
        )


def report_leftovers(leftovers: list[dict], kept: list[dict]) -> None:
    def print_items(items: list[dict]) -> None:
        for item in items:
            path = os.path.relpath(item["path"], REPO_ROOT)
            print(f"  {format_size(item['size']):>9}  {path}  ({item['reason']})")

    print(f"Leftovers ({format_size(total_size(leftovers))}):" if leftovers else "No leftovers.")
    print_items(leftovers)
    if kept:
        print("Kept:")
        print_items(kept)
    if leftovers:
        print("Check the list and remove what you no longer need by hand (git worktree remove <path> for worktrees).")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--warn", action="store_true", help="print one warning line when leftovers pile up")
    parser.add_argument(
        "--remove-finished-worktrees",
        action="store_true",
        help="remove clean, fully pushed worktrees whose branch is merged or upstream is gone, with their branches",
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
        report_finished_worktrees(*remove_finished_worktrees())
        return 0
    if args.remove_empty_dirs:
        report_removed_folders(remove_empty_dirs(REPO_ROOT))
        return 0
    leftovers, kept = collect(
        os.path.abspath(args.build_dir),
        os.path.abspath(args.scratch_dir),
        args.build_days,
        args.output_days,
        time.time(),
    )
    if args.warn:
        warn_about_leftovers(leftovers)
    else:
        report_leftovers(leftovers, kept)
    return 0


if __name__ == "__main__":
    sys.exit(main())
