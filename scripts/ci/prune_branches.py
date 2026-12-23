#!/usr/bin/env python3
"""Deletes branches and Actions caches of this repository that are no longer needed. Run daily by
.github/workflows/prune-branches.yml.

    python3 -I -B scripts/ci/prune_branches.py --dry-run   # only print what would be deleted
    python3 -I -B scripts/ci/prune_branches.py             # delete (CI: GH_TOKEN with contents: write, actions: write)

Deleted: a branch whose pull requests (head = the branch) are all merged, or closed without merging over a day ago, and
whose last commit is the head of one of them (a branch name is reused for the next pull request);
a scratch/* branch with no pull request whose last commit is over a day old.
Kept: main, gh-readonly-queue/* (merge queue), protected branches, any branch with an open pull request, a pull
request closed without merging less than a day ago (it may be reopened), and any other branch whose last commit no
pull request has (listed as stale once that commit is over 7 days old, never deleted). A branch whose pull requests
cannot be listed is kept.
A deleted pull request branch can be restored from its pull request page. Prints one `deleted:`, `failed:` or
`stale:` line per branch, which the daily quality report reads.

Actions caches: deleted when their ref can never use them again, that is a pull request that is no longer open
(refs/pull/N/merge) or a branch that no longer exists (deleted by this run or earlier). Caches of main, of the merge
queue (gh-readonly-queue/*), of open pull requests, of existing branches and of any other ref are kept. If a listing
fails, no cache is deleted. Prints one `cache: deleted` or `cache: failed` line per cache and a `cache: pruned` total.
Needs the GitHub CLI `gh`; standard library only.
"""

import argparse
import datetime
import json
import os
import re
import subprocess
import sys
import urllib.parse

STALE_DAYS = 7


def parse_time(text: str) -> datetime.datetime:
    return datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))


def decide(
    name: str, tip: str, pull_requests: list[dict], last_commit: datetime.datetime, now: datetime.datetime
) -> tuple:
    """Returns ("delete" | "stale" | "keep", reason) for one branch whose last commit is `tip`."""
    if name == "main" or name.startswith("gh-readonly-queue/"):
        return "keep", "protected name"
    if any(pull["state"] == "open" for pull in pull_requests):
        return "keep", "open pull request"
    refused = [parse_time(pull["closed_at"]) for pull in pull_requests if not pull.get("merged_at")]
    if refused and now - max(refused) < datetime.timedelta(days=1):
        return "keep", "closed less than a day ago"
    if any(pull["head"]["sha"] == tip for pull in pull_requests):
        numbers = ", ".join(f"#{pull['number']}" for pull in pull_requests)
        return "delete", f"pull request {numbers} {'closed' if refused else 'merged'}"
    age_days = (now - last_commit).days
    if name.startswith("scratch/") and not pull_requests and age_days >= 1:
        return "delete", f"scratch branch, no pull request, {age_days} days old"
    if age_days >= STALE_DAYS:
        return "stale", f"commits in no pull request, {age_days} days old"
    return "keep", "recent commits in no pull request"


def decide_cache(ref: str, open_pull_numbers: set[int], branch_names: set[str]) -> tuple:
    """Returns ("delete" | "keep", reason) for one Actions cache, by the ref that created it."""
    pull = re.fullmatch(r"refs/pull/([0-9]+)/(merge|head)", ref)
    if pull:
        if int(pull.group(1)) in open_pull_numbers:
            return "keep", "open pull request"
        return "delete", f"pull request #{pull.group(1)} no longer open"
    if not ref.startswith("refs/heads/"):
        return "keep", "not a branch or pull request ref"
    name = ref.removeprefix("refs/heads/")
    if name == "main" or name.startswith("gh-readonly-queue/"):
        return "keep", "protected name"
    if name in branch_names:
        return "keep", "branch exists"
    return "delete", "branch deleted"


def github(*arguments: str) -> subprocess.CompletedProcess:
    return subprocess.run(["gh", "api", *arguments], capture_output=True, encoding="utf-8", check=False)


def get_json(path: str):
    result = github(path)
    return json.loads(result.stdout) if result.returncode == 0 and result.stdout.strip() else None


def get_pages(path: str, field: str | None = None) -> list | None:
    """Every page of a listing (field = the list inside each page's object), or None if any page fails."""
    items: list = []
    page = 1
    separator = "&" if "?" in path else "?"
    while True:
        batch = get_json(f"{path}{separator}per_page=100&page={page}")
        if field is not None:
            batch = batch.get(field) if isinstance(batch, dict) else None
        if not isinstance(batch, list):
            return None
        items += batch
        if len(batch) < 100:
            return items
        page += 1


def prune_caches(repository: str, caches: list[dict], branch_names: set[str], dry_run: bool) -> None:
    open_pulls = get_pages(f"repos/{repository}/pulls?state=open")
    if open_pulls is None:
        print("cache: failed listing open pull requests, no cache deleted")
        return
    open_pull_numbers = {pull["number"] for pull in open_pulls}
    count = 0
    total = 0
    for cache in caches:
        verdict, reason = decide_cache(cache["ref"], open_pull_numbers, branch_names)
        if verdict != "delete":
            continue
        size = cache.get("size_in_bytes", 0)
        label = f"{cache['key']} @ {cache['ref']} bytes={size} ({reason})"
        if dry_run:
            print(f"cache: deleted {label} [dry run]")
        elif github("-X", "DELETE", f"repos/{repository}/actions/caches/{cache['id']}").returncode == 0:
            print(f"cache: deleted {label}")
        else:
            print(f"cache: failed {label}")
            continue
        count += 1
        total += size
    print(f"cache: pruned count={count} bytes={total}" + (" [dry run]" if dry_run else ""))


def main(arguments: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dry-run", action="store_true", help="print what would be deleted, delete nothing")
    parser.add_argument("--repository", default=os.environ.get("GITHUB_REPOSITORY", "Plana-Engine/PlanaEngine"))
    options = parser.parse_args(arguments)
    owner = options.repository.split("/")[0]
    now = datetime.datetime.now(datetime.timezone.utc)

    caches = get_pages(f"repos/{options.repository}/actions/caches", "actions_caches")
    branches = get_pages(f"repos/{options.repository}/branches")
    if branches is None:
        print("failed: listing branches, nothing deleted")
        return 1
    branch_names = {branch["name"] for branch in branches}

    for branch in branches:
        name = branch["name"]
        if branch.get("protected"):
            continue
        head = urllib.parse.quote(f"{owner}:{name}", safe="")
        tip = branch["commit"]["sha"]
        pull_requests = get_pages(f"repos/{options.repository}/pulls?state=all&head={head}")
        if pull_requests is None:
            print(f"failed: {name} (listing its pull requests), kept")
            continue
        commit = get_json(f"repos/{options.repository}/commits/{tip}") or {}
        committed = commit.get("commit", {}).get("committer", {}).get("date")
        last_commit = parse_time(committed) if committed else now
        verdict, reason = decide(name, tip, pull_requests, last_commit, now)
        if verdict == "stale":
            print(f"stale: {name} ({reason})")
        if verdict != "delete":
            continue
        if options.dry_run:
            print(f"deleted: {name} ({reason}) [dry run]")
            branch_names.discard(name)
            continue
        reference = urllib.parse.quote(name, safe="/")
        result = github("-X", "DELETE", f"repos/{options.repository}/git/refs/heads/{reference}")
        if result.returncode == 0:
            print(f"deleted: {name} ({reason})")
            branch_names.discard(name)
        else:
            print(f"failed: {name} ({reason}): {result.stderr.strip()[:200]}")

    if caches is None:
        print("cache: failed listing caches, no cache deleted")
    else:
        prune_caches(options.repository, caches, branch_names, options.dry_run)
    return 0


if __name__ == "__main__":
    sys.exit(main())
