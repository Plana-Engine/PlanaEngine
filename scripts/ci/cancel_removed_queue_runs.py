"""CI only: cancels the merge queue runs of entries that GitHub has taken out of the queue.

When an entry leaves the queue, GitHub builds every entry behind it again on a new branch, but the runs on the old
branches go on. Nobody reads their results, and they hold the runners the new runs wait for.

Needs GH_TOKEN (actions write) and GH_REPO.
"""

import json
import os
import subprocess
import sys

QUEUE_BRANCHES = "gh-readonly-queue"


def api(path: str, *arguments: str):
    command = ["gh", "api", f"repos/{os.environ['GH_REPO']}/{path}", *arguments]
    text = subprocess.run(command, stdout=subprocess.PIPE, encoding="utf-8", check=True).stdout
    return json.loads(text) if text else None


def unfinished_queue_runs() -> list[dict]:
    runs = {}
    for status in ("in_progress", "queued", "pending"):
        for run in api(f"actions/runs?event=merge_group&status={status}&per_page=100")["workflow_runs"]:
            runs[run["id"]] = run
    return list(runs.values())


def runs_of_removed_entries(runs: list[dict], queue_branches: set[str]) -> list[dict]:
    return [run for run in runs if run["head_branch"] not in queue_branches]


def main() -> int:
    # The runs before the branches: a branch exists before its run, so a run listed here without one has lost it.
    runs = unfinished_queue_runs()
    references = api(f"git/matching-refs/heads/{QUEUE_BRANCHES}")
    branches = {reference["ref"].removeprefix("refs/heads/") for reference in references}
    for run in runs_of_removed_entries(runs, branches):
        print(f"{run['head_branch']} has left the queue: cancelling {run['html_url']}")
        try:
            api(f"actions/runs/{run['id']}/cancel", "-X", "POST")
        except subprocess.CalledProcessError:
            print("GitHub refused; the run may have just ended.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
