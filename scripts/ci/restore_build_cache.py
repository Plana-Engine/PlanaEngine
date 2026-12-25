"""CI only: starts a job's build from the compiler cache of the nearest earlier runs (.github/workflows/ci.yml).

Every build job uploads the compiler cache entries it used as an artifact named <cache prefix>-<runner image>. The
entries are found by content, so caches of several runs add up. This takes the newest artifact of the job's name from:

  main line      the merge queue run of the commit this run builds on. Main only takes commits from the queue, so that
                 is the run of main's newest commit, or of the queue entry ahead. Without one, the commit before it, ...
  pull request   the last run of the same pull request.

An actions/cache entry could not do this: a merge queue run cannot read what a pull request run or the entry ahead of
it saved, and main's own entry came three merges late on average.

Prints `main_line=true` for $GITHUB_OUTPUT when the first one was found; the job reads the actions/cache entry of main
otherwise. A download that fails is a warning: the job then only compiles more.

usage: restore_build_cache.py <artifact name> <directory the archive is unpacked in>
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
MAIN_LINE_COMMITS = 30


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
    name, directory = sys.argv[1], Path(sys.argv[2])
    found = {}
    try:
        artifacts = github(f"actions/artifacts?name={name}&per_page=100")["artifacts"]
        chosen = choose(artifacts, main_line_commits(), pull_request_branch())
        for source, artifact in zip(("main line", "pull request"), chosen, strict=True):
            if artifact is None:
                print(f"{source}: no build cache named {name}", file=sys.stderr)
                continue
            print(f"{source}: build cache of {artifact['workflow_run']['head_sha'][:9]}", file=sys.stderr)
            unpack(artifact, directory)
            found[source] = True
    except (subprocess.CalledProcessError, OSError, zipfile.BadZipFile, tarfile.TarError, KeyError) as error:
        detail = error.stderr if isinstance(error, subprocess.CalledProcessError) else None
        print(f"::warning::Build cache of an earlier run not restored: {error} {detail or ''}", file=sys.stderr)
    print(f"main_line={'true' if 'main line' in found else 'false'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
