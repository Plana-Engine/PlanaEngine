"""CI only: keeps the issue "main is red" (.github/workflows/main-health.yml).

  report <run id>  acts on a finished CI run of main. Failed: runs its failed jobs once more; failed again: opens the
                   issue, with the failed tests and the pull requests merged since main last passed. Passed: closes the
                   issue, and starts a release when the commit changes something people receive.
  passed <commit>  fails unless a CI run of main on exactly this commit finished and passed.

Needs GH_TOKEN (report: actions and issues write; passed: actions read) and GH_REPO.
"""

import json
import os
import re
import subprocess
import sys

TITLE = "main is red"
# Markdown under content/ and src/ is part of the program. The first job of ci.yml has the same pattern.
DOCUMENT = re.compile(r"^docs/|^(?!.*\b(content|src)/).*\.md$")


def gh(*arguments: str) -> str:
    result = subprocess.run(["gh", *arguments], stdout=subprocess.PIPE, encoding="utf-8", errors="replace", check=True)
    return result.stdout


def api(path: str, *arguments: str):
    text = gh("api", f"repos/{os.environ['GH_REPO']}/{path}", *arguments)
    return json.loads(text) if text else None


def open_issue() -> dict | None:
    # Anyone can open an issue with this title; only the ones of this script count.
    issues = api("issues?state=open&creator=github-actions%5Bbot%5D&per_page=100")
    return next((issue for issue in issues if issue["title"] == TITLE), None)


def failed_tests(log: str) -> list[str]:
    """The lines `test drawing::a_cube ... FAILED` of cargo test and `FAIL: test_a (test_b.B.test_a)` of unittest."""
    found = re.findall(r" test (\S+) \.\.\. FAILED| (?:FAIL|ERROR): \w+ \((\S+)\)", log)
    return [rust or python for rust, python in found]


def describe(jobs: list[dict], tests: dict[int, list[str]], commits: list[str], run_url: str) -> str:
    lines = [f"The checks that run after a merge failed twice in [this run]({run_url}).", "", "Failed:"]
    for job in jobs:
        steps = ", ".join(step["name"] for step in job["steps"] if step["conclusion"] == "failure")
        lines.append(f"- [{job['name']}]({job['html_url']}): {steps}")
        lines += [f"  - {test}" for test in tests[job["id"]]]
    lines += ["", "Merged since main last passed:", *(f"- {commit}" for commit in commits), ""]
    lines.append("Fix it, or revert the pull request that broke it. Only commits that pass are released.")
    return "\n".join(lines)


def open_report(run: dict) -> None:
    jobs = api(f"actions/runs/{run['id']}/jobs?per_page=100")["jobs"]
    # The job `CI` only repeats the result of the others.
    failed = [job for job in jobs if job["conclusion"] == "failure" and job["name"] != "CI"]
    tests = {
        job["id"]: failed_tests(
            gh("api", "--allow-escape-sequences", f"repos/{os.environ['GH_REPO']}/actions/jobs/{job['id']}/logs")
        )
        for job in failed
    }
    green = api("actions/workflows/ci.yml/runs?branch=main&event=push&status=success&per_page=1")["workflow_runs"]
    commits = [run["head_sha"]]
    if green:
        # Every merge since then, also those whose own run gave way to a newer one.
        comparison = api(f"compare/{green[0]['head_sha']}...{run['head_sha']}")
        commits = [commit["commit"]["message"].splitlines()[0] for commit in comparison["commits"]]
    body = describe(failed, tests, commits, run["html_url"])
    print(body)
    api("issues", "-f", f"title={TITLE}", "-f", f"body={body}")


def people_receive(path: str) -> bool:
    if path.startswith("scripts/"):
        return path.startswith("scripts/release/")
    return not path.startswith((".github/", "tests/")) and not DOCUMENT.search(path)


def changes_the_release(commit: str) -> bool:
    latest = json.loads(gh("release", "download", "--pattern", "manifest.json", "--output", "-"))
    if "installer" not in latest:
        print("The latest release is of the C++ engine: a person starts release.yml for the first one in Rust.")
        return False
    # Releases up to 0.1.59 name no commit; their tag is on it.
    released = latest.get("commit", f"v{latest['version']}")
    files = api(f"compare/{released}...{commit}").get("files", [])
    # GitHub lists 300 files at most.
    return len(files) >= 300 or any(people_receive(file["filename"]) for file in files)


def passed(commit: str) -> bool:
    runs = api(f"actions/workflows/ci.yml/runs?branch=main&event=push&status=success&head_sha={commit}")
    return bool(runs["workflow_runs"])


def report(run: dict) -> None:
    issue = open_issue()
    if run["conclusion"] == "failure" and run["run_attempt"] == 1:
        api(f"actions/runs/{run['id']}/rerun-failed-jobs", "-X", "POST")
    elif run["conclusion"] == "failure" and issue is None:
        open_report(run)
    elif run["conclusion"] == "success":
        if issue is not None:
            api(f"issues/{issue['number']}", "-X", "PATCH", "-f", "state=closed")
        if changes_the_release(run["head_sha"]):
            gh("workflow", "run", "release.yml", "--ref", "main", "-f", f"commit={run['head_sha']}")


def main() -> int:
    if sys.argv[1] == "report":
        report(api(f"actions/runs/{sys.argv[2]}"))
        return 0
    if not passed(sys.argv[2]):
        print(f"::error::No CI run of main has passed on {sys.argv[2]}, so it is not released.")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
