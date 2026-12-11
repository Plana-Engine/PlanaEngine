#!/usr/bin/env python3
"""Fails when the current branch breaks the stacked pull request workflow (scripts/pre_pr_check.ps1, step stack).

A change that needs another open pull request is built on top of that pull request's branch (stacked):
  1. Branch from the lower pull request's branch, push, and open the upper one against main as a draft
     (`gh pr create --draft --base main`). Its diff shows the lower one's changes too until that merges.
  2. When the lower one changes, rebase the upper branch onto the lower branch's new tip and force-push.
  3. Once the merge queue squash-merges the lower one, drop its original commits from the upper branch:
     `git rebase --onto origin/main <last lower commit>` (this script prints the commit), force-push
     (`git push --force-with-lease`), then `gh pr ready <number>`; auto-merge turns on
     (.github/workflows/auto-merge.yml).
     In a stack of three or more, rebase the top branch with `--update-refs` so the branches in between move too.

What it refuses, each a past incident:
  - A pull request whose base is not main: auto-merge lands it at once in the other branch, failing checks included,
    and the change never reaches main.
  - A branch that still carries the commits of a pull request that already merged: main has them as one squashed
    commit, so merging origin/main conflicts, and the queue sees the changes twice. Runs before the merge step.
  - A ready pull request stacked with another ready one: the queue would merge the upper one with the lower one's
    changes inside it. Only the lowest pull request of a stack is ready; the others stay drafts.

Usage: python scripts/check_pr_stack.py
Exit codes: 0 fine, 1 a problem (with the command that fixes it), 2 skipped (no `gh`, or it failed).
Standard library, git and the GitHub CLI only.
"""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True  # importing a sibling script must leave no __pycache__

from check_open_pr_conflicts import (  # noqa: E402
    EXIT_SKIPPED,
    OPEN_PULL_REQUEST_LIMIT,
    PullRequest,
    carried_commits,
    git,
    list_pull_requests,
    own_commits,
)

# Merged pull requests looked at for leftover commits: a stack is rebased soon after its lower pull request merges.
RECENT_MERGED_PULL_REQUESTS = 40


def merged_carried(merged: list[PullRequest], own: list[str]) -> list[tuple[PullRequest, str]]:
    """Each merged pull request this branch still carries commits of, with the newest such commit: the point to
    rebase from."""
    return [(pull_request, carried[0]) for pull_request in merged if (carried := carried_commits(pull_request, own))]


def stacked_problems(current: PullRequest | None, others: list[PullRequest], own: list[str]) -> list[str]:
    """Problems of this branch's own pull request (None before it is opened) against the other open ones."""
    problems = []
    if current is not None and current.base != "main":
        problems.append(
            f"#{current.number} targets {current.base}, not main: auto-merge would land it there. "
            f"Run: gh pr edit {current.number} --base main"
        )
    ready_partners = [other for other in others if not other.draft and carried_commits(other, own)]
    if ready_partners and (current is None or not current.draft):
        numbers = ", ".join(f"#{other.number}" for other in ready_partners)
        fix = (
            "open it with gh pr create --draft --base main"
            if current is None
            else f"run gh pr ready {current.number} --undo (if this branch is the upper one)"
        )
        problems.append(
            f"this branch is stacked with {numbers}, which is ready; only the lowest pull request of a stack is "
            f"ready, the upper ones stay drafts until it merges: {fix}"
        )
    return problems


def main() -> int:
    if git("fetch", "--quiet", "origin", "main").returncode != 0:
        print("check_pr_stack: git fetch origin main failed")
        return EXIT_SKIPPED
    try:
        open_pull_requests = list_pull_requests("open", OPEN_PULL_REQUEST_LIMIT)
        merged = list_pull_requests("merged", RECENT_MERGED_PULL_REQUESTS)
    except FileNotFoundError:
        print("check_pr_stack: SKIP, the GitHub CLI (gh) is not installed")
        return EXIT_SKIPPED
    if open_pull_requests is None or merged is None:
        return EXIT_SKIPPED

    own = own_commits("origin/main")
    current_branch = git("branch", "--show-current").stdout.strip()
    current = next((pull_request for pull_request in open_pull_requests if pull_request.branch == current_branch), None)
    others = [pull_request for pull_request in open_pull_requests if pull_request.branch != current_branch]

    problems = stacked_problems(current, others, own)
    for pull_request, last_commit in merged_carried(merged, own):
        problems.append(
            f"this branch still carries the commits of #{pull_request.number} {pull_request.title}, which merged as "
            f"one squashed commit. Run: git rebase --onto origin/main {last_commit} && git push --force-with-lease"
        )
    for problem in problems:
        print(f"check_pr_stack: {problem}")
    if problems:
        return 1
    print("check_pr_stack: the branch's stack is fine")
    return 0


if __name__ == "__main__":
    sys.exit(main())
