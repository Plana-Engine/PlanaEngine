#!/usr/bin/env python3
"""Fails when the current branch conflicts with another open pull request (scripts/check/pre_pr_check.py, step
open-prs).

Two pull requests that each merge cleanly into main can still conflict with each other; the merge queue then drops the
second one. This merges HEAD with the head of every other open pull request (drafts included) in memory
(`git merge-tree`, no worktree, no build) and reports each pull request whose conflicts touch a file this branch
changes against origin/main. Conflicts only in files this branch leaves alone are that pull request's own business
(it conflicts with main) and are not reported.

The list comes from GitHub's REST API, because cloud sessions refuse GraphQL, which `gh pr` needs.

Usage: python scripts/check/check_open_pr_conflicts.py
Exit codes: 0 no conflict, 1 conflicts (listed by pull request and file), 2 skipped (no `gh`, or it failed).
Standard library, git and the GitHub CLI only.
"""

from __future__ import annotations

import json
import subprocess
import sys
from dataclasses import dataclass

EXIT_SKIPPED = 2
# One page holds at most 100, far more than are ever open at once.
OPEN_PULL_REQUESTS = "repos/{owner}/{repo}/pulls?state=open&per_page=100"


@dataclass(frozen=True)
class PullRequest:
    number: int
    title: str
    branch: str


def git(*args: str) -> subprocess.CompletedProcess:
    return subprocess.run(["git", *args], capture_output=True, text=True, check=False)


def changed_files(base: str, head: str) -> set[str]:
    return set(git("diff", "--name-only", f"{base}...{head}").stdout.split())


def conflicting_files(ours: str, theirs: str) -> list[str]:
    """Files `git merge-tree` cannot merge cleanly; empty when the merge is clean."""
    result = git("merge-tree", "--write-tree", "--name-only", "--no-messages", ours, theirs)
    if result.returncode == 0:
        return []
    if result.returncode != 1:
        raise RuntimeError(f"git merge-tree {ours} {theirs} failed: {result.stderr.strip()}")
    return sorted(set(result.stdout.splitlines()[1:]))


def conflicts_with(pull_request_ref: str, base: str, head: str = "HEAD") -> list[str]:
    """Files where `head` and the pull request conflict and that `head` itself changes against `base`."""
    ours = changed_files(base, head)
    return [path for path in conflicting_files(head, pull_request_ref) if path in ours]


def list_open_pull_requests() -> list[PullRequest] | None:
    """None when `gh` fails. Raises FileNotFoundError without `gh`."""
    result = subprocess.run(
        ["gh", "api", OPEN_PULL_REQUESTS], capture_output=True, text=True, encoding="utf-8", check=False
    )
    if result.returncode != 0:
        print(f"check_open_pr_conflicts: gh api failed: {result.stderr.strip()}")
        return None
    return [PullRequest(item["number"], item["title"], item["head"]["ref"]) for item in json.loads(result.stdout)]


def main() -> int:
    try:
        pull_requests = list_open_pull_requests()
    except FileNotFoundError:
        print("check_open_pr_conflicts: SKIP, the GitHub CLI (gh) is not installed")
        return EXIT_SKIPPED
    if pull_requests is None:
        return EXIT_SKIPPED
    current_branch = git("branch", "--show-current").stdout.strip()
    others = [pull_request for pull_request in pull_requests if pull_request.branch != current_branch]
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
            "check_open_pr_conflicts: wait until those pull requests merge, merge origin/main into this branch, then "
            "run this script again. Never merge another pull request's branch into a ready one: its changes would "
            "arrive twice."
        )
        return 1
    print(f"check_open_pr_conflicts: merges cleanly with {len(others)} open pull requests")
    return 0


if __name__ == "__main__":
    sys.exit(main())
