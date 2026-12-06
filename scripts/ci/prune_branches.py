#!/usr/bin/env python3
"""Deletes branches of this repository that are no longer needed. Run daily by .github/workflows/prune-branches.yml.

    python3 -I -B scripts/ci/prune_branches.py --dry-run   # only print what would be deleted
    python3 -I -B scripts/ci/prune_branches.py             # delete (CI: GH_TOKEN with contents: write)

Deleted: a branch whose pull requests (head = the branch) are all merged, or closed without merging over a day ago;
a scratch/* branch with no pull request whose last commit is over a day old.
Kept: main, gh-readonly-queue/* (merge queue), protected branches, any branch with an open pull request, a pull
request closed without merging less than a day ago (it may be reopened), and any other branch with no pull request
(listed as stale once its last commit is over 7 days old, never deleted).
A deleted pull request branch can be restored from its pull request page. Prints one `deleted:`, `failed:` or
`stale:` line per branch, which the daily quality report reads. Needs the GitHub CLI `gh`; standard library only.
"""

import argparse
import datetime
import json
import os
import subprocess
import sys
import urllib.parse

STALE_DAYS = 7


def parse_time(text: str) -> datetime.datetime:
    return datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))


def decide(name: str, pull_requests: list[dict], last_commit: datetime.datetime, now: datetime.datetime) -> tuple:
    """Returns ("delete" | "stale" | "keep", reason) for one branch."""
    if name == "main" or name.startswith("gh-readonly-queue/"):
        return "keep", "protected name"
    if any(pull["state"] == "open" for pull in pull_requests):
        return "keep", "open pull request"
    numbers = ", ".join(f"#{pull['number']}" for pull in pull_requests)
    if any(pull.get("merged_at") for pull in pull_requests):
        return "delete", f"pull request {numbers} merged"
    if pull_requests:
        last_closed = max(parse_time(pull["closed_at"]) for pull in pull_requests)
        if now - last_closed < datetime.timedelta(days=1):
            return "keep", "closed less than a day ago"
        return "delete", f"pull request {numbers} closed"
    age_days = (now - last_commit).days
    if name.startswith("scratch/") and age_days >= 1:
        return "delete", f"scratch branch, no pull request, {age_days} days old"
    if age_days >= STALE_DAYS:
        return "stale", f"no pull request, {age_days} days old"
    return "keep", "recent branch without a pull request"


def github(*arguments: str) -> subprocess.CompletedProcess:
    return subprocess.run(["gh", "api", *arguments], capture_output=True, encoding="utf-8", check=False)


def get_json(path: str):
    result = github(path)
    return json.loads(result.stdout) if result.returncode == 0 and result.stdout.strip() else None


def main(arguments: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dry-run", action="store_true", help="print what would be deleted, delete nothing")
    parser.add_argument("--repository", default=os.environ.get("GITHUB_REPOSITORY", "Plana-Engine/PlanaEngine"))
    options = parser.parse_args(arguments)
    owner = options.repository.split("/")[0]
    now = datetime.datetime.now(datetime.timezone.utc)

    branches: list[dict] = []
    page = 1
    while True:
        batch = get_json(f"repos/{options.repository}/branches?per_page=100&page={page}") or []
        branches += batch
        if len(batch) < 100:
            break
        page += 1

    for branch in branches:
        name = branch["name"]
        if branch.get("protected"):
            continue
        head = urllib.parse.quote(f"{owner}:{name}", safe="")
        pull_requests = get_json(f"repos/{options.repository}/pulls?state=all&head={head}&per_page=30") or []
        commit = get_json(f"repos/{options.repository}/commits/{branch['commit']['sha']}") or {}
        committed = commit.get("commit", {}).get("committer", {}).get("date")
        last_commit = parse_time(committed) if committed else now
        verdict, reason = decide(name, pull_requests, last_commit, now)
        if verdict == "stale":
            print(f"stale: {name} ({reason})")
        if verdict != "delete":
            continue
        if options.dry_run:
            print(f"deleted: {name} ({reason}) [dry run]")
            continue
        reference = urllib.parse.quote(name, safe="/")
        result = github("-X", "DELETE", f"repos/{options.repository}/git/refs/heads/{reference}")
        if result.returncode == 0:
            print(f"deleted: {name} ({reason})")
        else:
            print(f"failed: {name} ({reason}): {result.stderr.strip()[:200]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
