#!/usr/bin/env python3
"""Fails when the current branch conflicts with another open pull request (scripts/pre_pr_check.ps1, step open-prs).

Two pull requests that each merge cleanly into main can still conflict with each other; the merge queue then drops the
second one. This merges HEAD with the head of every other open pull request (drafts included) in memory
(`git merge-tree`, no worktree, no build) and reports each pull request whose conflicts touch a file this branch
changes against origin/main. Conflicts only in files this branch leaves alone are that pull request's own business
(it conflicts with main) and are not reported. A pull request stacked with this branch (scripts/check_pr_stack.py) is
skipped: the upper one takes in the lower one's later changes when it is rebased onto main.

Usage: python scripts/check_open_pr_conflicts.py
Exit codes: 0 no conflict, 1 conflicts (listed by pull request and file), 2 skipped (no `gh`, or it failed).
Standard library, git and the GitHub CLI only.
"""

from __future__ import annotations

import json
import subprocess
import sys
from dataclasses import dataclass

EXIT_SKIPPED = 2
# GitHub refuses a list with commits past about 49 pull requests; far more than are ever open at once.
OPEN_PULL_REQUEST_LIMIT = 40


@dataclass(frozen=True)
class PullRequest:
    number: int
    title: str
    branch: str
    base: str = "main"
    draft: bool = False
    commits: tuple[str, ...] = ()


def git(*args: str) -> subprocess.CompletedProcess:
    return subprocess.run(["git", *args], capture_output=True, text=True, check=False)


def own_commits(base: str, head: str = "HEAD") -> list[str]:
    """The commits of `head` that `base` lacks, newest first (a commit comes before its ancestors)."""
    return git("rev-list", "--topo-order", f"{base}..{head}").stdout.split()


def carried_commits(pull_request: PullRequest, own: list[str]) -> list[str]:
    """The pull request's commits this branch also has beyond main, in the order of `own`: non-empty when one of the
    two is stacked on the other."""
    theirs = set(pull_request.commits)
    return [commit for commit in own if commit in theirs]


def changed_files(base: str, head: str) -> set[str]:
    return set(git("diff", "--name-only", f"{base}...{head}").stdout.split())


def conflicting_files(ours: str, theirs: str) -> list[str]:
    """Files `git merge-tree` cannot merge cleanly; empty when the merge is clean."""
    result = git("merge-tree", "--write-tree", "--name-only", "--no-messages", ours, theirs)
    if result.returncode == 0:
        return []
    if result.returncode != 1:
        raise RuntimeError(f"git merge-tree {ours} {theirs} failed: {result.stderr.strip()}")
    # Exit code 1: the tree id, then one conflicted path per line.
    return sorted(set(result.stdout.splitlines()[1:]))


def conflicts_with(pull_request_ref: str, base: str, head: str = "HEAD") -> list[str]:
    """Files where `head` and the pull request conflict and that `head` itself changes against `base`."""
    ours = changed_files(base, head)
    return [path for path in conflicting_files(head, pull_request_ref) if path in ours]


def list_pull_requests(state: str, limit: int) -> list[PullRequest] | None:
    """The repository's pull requests in `state` (open, merged), newest first; None when `gh` fails. Raises
    FileNotFoundError without `gh`."""
    fields = "number,title,headRefName,baseRefName,isDraft,commits"
    result = subprocess.run(
        ["gh", "pr", "list", "--state", state, "--limit", str(limit), "--json", fields],
        capture_output=True,
        text=True,
        encoding="utf-8",
        check=False,
    )
    if result.returncode != 0:
        print(f"check_open_pr_conflicts: gh pr list failed: {result.stderr.strip()}")
        return None
    return [
        PullRequest(
            item["number"],
            item["title"],
            item["headRefName"],
            item["baseRefName"],
            item["isDraft"],
            tuple(commit["oid"] for commit in item["commits"]),
        )
        for item in json.loads(result.stdout)
    ]


def main() -> int:
    try:
        pull_requests = list_pull_requests("open", OPEN_PULL_REQUEST_LIMIT)
    except FileNotFoundError:
        print("check_open_pr_conflicts: SKIP, the GitHub CLI (gh) is not installed")
        return EXIT_SKIPPED
    if pull_requests is None:
        return EXIT_SKIPPED
    current_branch = git("branch", "--show-current").stdout.strip()
    own = own_commits("origin/main")
    others = []
    for pull_request in pull_requests:
        if pull_request.branch == current_branch:
            continue
        if carried_commits(pull_request, own):
            print(f"check_open_pr_conflicts: #{pull_request.number} is stacked with this branch, not checked")
            continue
        others.append(pull_request)
    if not others:
        print("check_open_pr_conflicts: no other open pull requests")
        return 0
    refspecs = [f"+refs/pull/{other.number}/head:refs/plana-open-pr/{other.number}" for other in others]
    fetched = git("fetch", "--quiet", "origin", *refspecs)
    if fetched.returncode != 0:
        print(f"check_open_pr_conflicts: fetching the pull requests failed: {fetched.stderr.strip()}")
        return EXIT_SKIPPED

    failed = False
    try:
        for pull_request in others:
            files = conflicts_with(f"refs/plana-open-pr/{pull_request.number}", "origin/main")
            if files:
                failed = True
                print(f"check_open_pr_conflicts: conflicts with #{pull_request.number} {pull_request.title}:")
                for path in files:
                    print(f"  {path}")
    finally:
        for pull_request in others:
            git("update-ref", "-d", f"refs/plana-open-pr/{pull_request.number}")
    if failed:
        print(
            "check_open_pr_conflicts: wait until those pull requests merge, then run this script again (the merge step "
            "takes in origin/main), or stack this branch on one of them (scripts/check_pr_stack.py says how). Never "
            "merge another pull request's branch into a ready one: its changes would arrive twice."
        )
        return 1
    print(f"check_open_pr_conflicts: merges cleanly with {len(others)} open pull requests")
    return 0


if __name__ == "__main__":
    sys.exit(main())
