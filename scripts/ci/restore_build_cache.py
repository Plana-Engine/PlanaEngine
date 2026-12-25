"""CI only: starts a job's build from the compiler cache of the nearest earlier runs (.github/workflows/ci.yml).

Every build job uploads the compiler cache entries it used as an artifact named <cache prefix>-<runner image>. The
entries are found by content, so caches of several runs add up. This takes the newest artifact of the job's name from:

  main line      the merge queue run of the commit this run builds on. Main only takes commits from the queue, so that
                 is the run of main's newest commit, or of the queue entry ahead. Without one, the commit before it, ...
  pull request   the last run of the same pull request, of this job and of the further jobs named (the clang-tidy jobs
                 compile the objects that the build in the merge queue needs).

An actions/cache entry could not do this: a merge queue run cannot read what a pull request run or the entry ahead of
it saved. A download that fails is a warning: the job then only compiles more.

usage: restore_build_cache.py <directory the archives are unpacked in> <runner image> <cache prefix>...
Needs GH_TOKEN (actions: read, pull-requests: read), GH_REPO, EVENT_NAME, and PULL_REQUEST_BRANCH or MERGE_GROUP_REF.
"""

import json
import os
import re
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile
from pathlib import Path

ARCHIVE = "build-cache.tar"
MAIN_LINE_COMMITS = 100


def github(path: str):
    result = subprocess.run(["gh", "api", f"repos/{os.environ['GH_REPO']}/{path}"], capture_output=True, check=True)
    return json.loads(result.stdout)


def main_line_commits() -> list[str]:
    """The commit this run builds, then the ones before it. A pull request's merge commit has main as first parent."""
    commits = subprocess.run(["git", "rev-parse", "HEAD", "HEAD^1"], capture_output=True, text=True, check=True)
    head, parent = commits.stdout.split()
    return [head, *(commit["sha"] for commit in github(f"commits?sha={parent}&per_page={MAIN_LINE_COMMITS}"))]


def pull_request_branch() -> str:
    if os.environ["EVENT_NAME"] == "pull_request":
        return os.environ["PULL_REQUEST_BRANCH"]
    entry = re.search(r"/pr-(\d+)-", os.environ.get("MERGE_GROUP_REF", ""))
    return github(f"pulls/{entry[1]}")["head"]["ref"] if entry else ""


def choose(artifacts: list[dict], commits: list[str], branch: str) -> tuple[dict | None, dict | None]:
    """The main line artifact and the pull request's artifact, from a list with the newest first."""
    # A fork's pull request can upload under any name, so only runs of this repository's own branches count.
    own = [
        artifact
        for artifact in artifacts
        if not artifact["expired"]
        and artifact["workflow_run"]["head_repository_id"] == artifact["workflow_run"]["repository_id"]
    ]
    by_commit: dict[str, dict] = {}
    for artifact in own:
        by_commit.setdefault(artifact["workflow_run"]["head_sha"], artifact)
    main_line = next((by_commit[commit] for commit in commits if commit in by_commit), None)
    pull_request = next((a for a in own if branch and a["workflow_run"]["head_branch"] == branch), None)
    return main_line, pull_request


def unpack(artifact: dict, directory: Path) -> None:
    start = time.monotonic()
    with tempfile.TemporaryDirectory(dir=directory) as temporary:
        download = Path(temporary) / "artifact.zip"
        with download.open("wb") as file:
            path = f"repos/{os.environ['GH_REPO']}/actions/artifacts/{artifact['id']}/zip"
            subprocess.run(["gh", "api", path], stdout=file, check=True)
        with (
            zipfile.ZipFile(download) as archive,
            archive.open(ARCHIVE) as content,
            tarfile.open(fileobj=content, mode="r|") as entries,
        ):
            entries.extractall(directory, filter="data")
    megabytes = artifact["size_in_bytes"] // 1_000_000
    print(f"  {megabytes} MB in {time.monotonic() - start:.0f} s", file=sys.stderr)


def main() -> int:
    directory, image, *prefixes = sys.argv[1:]
    try:
        commits, branch = main_line_commits(), pull_request_branch()
        for prefix in prefixes:
            artifacts = github(f"actions/artifacts?name={prefix}-{image}&per_page=100")["artifacts"]
            main_line, pull_request = choose(artifacts, commits if prefix == prefixes[0] else [], branch)
            for source, artifact in (("main line", main_line), ("pull request", pull_request)):
                if artifact is None:
                    continue
                print(f"{source}: {prefix} of {artifact['workflow_run']['head_sha'][:9]}", file=sys.stderr)
                unpack(artifact, Path(directory))
    except (subprocess.CalledProcessError, OSError, zipfile.BadZipFile, tarfile.TarError, KeyError) as error:
        detail = error.stderr if isinstance(error, subprocess.CalledProcessError) else None
        print(f"::warning::Build cache of an earlier run not restored: {error} {detail or ''}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
