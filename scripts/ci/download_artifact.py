"""CI only: downloads an artifact of this workflow run as a zip file, in pieces over several connections.

  download_artifact.py <artifact name> <zip file>

actions/download-artifact uses one connection. For the 3 GB build of the test jobs that is a minute as a rule, but over
three minutes in one job of ten and sometimes ten: one slow connection decides. Here a piece that stalls is fetched
again on a new connection while the others go on.

Needs GH_TOKEN (actions read), GH_REPO and GITHUB_RUN_ID.
"""

import json
import os
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

PIECE_BYTES = 64 * 1024 * 1024
CONNECTIONS = 12
ATTEMPTS = 6
# A piece below 4 MB/s for ten seconds starts over.
STALLED = ("--speed-limit", "4000000", "--speed-time", "10")


def run(*command: str) -> str:
    return subprocess.run(command, stdout=subprocess.PIPE, encoding="utf-8", check=True).stdout


def find_artifact(name: str) -> dict:
    path = f"repos/{os.environ['GH_REPO']}/actions/runs/{os.environ['GITHUB_RUN_ID']}/artifacts?name={name}"
    artifacts = json.loads(run("gh", "api", path))["artifacts"]
    if not artifacts:
        raise RuntimeError(f"this run has no artifact {name}")
    # A job that ran again has uploaded its artifact again.
    return max(artifacts, key=lambda artifact: artifact["id"])


def signed_url(artifact: dict) -> str:
    """GitHub answers with a redirect to the storage, which needs no token."""
    api = f"https://api.github.com/repos/{os.environ['GH_REPO']}/actions/artifacts/{artifact['id']}/zip"
    # The token goes in through a config on stdin, not through the command line.
    config = f'header = "Authorization: Bearer {os.environ["GH_TOKEN"]}"'
    command = ["curl", "-sS", "--fail", "--retry", "5", "-o", os.devnull, "-w", "%{redirect_url}", "-K", "-", api]
    return subprocess.run(command, input=config, stdout=subprocess.PIPE, encoding="utf-8", check=True).stdout


def pieces(size: int) -> list[tuple[int, int]]:
    """The first and the last byte of each piece."""
    return [(start, min(start + PIECE_BYTES, size) - 1) for start in range(0, size, PIECE_BYTES)]


def fetch(url: str, file: int, first: int, last: int) -> int:
    """Writes one piece at its place in the file and returns how often it had to start over."""
    for attempt in range(ATTEMPTS):
        command = ["curl", "-sS", "--fail", *STALLED, "--range", f"{first}-{last}", url]
        position = first
        with subprocess.Popen(command, stdout=subprocess.PIPE) as curl:
            while block := curl.stdout.read(1024 * 1024):
                position += os.pwrite(file, block, position)
        if curl.returncode == 0 and position == last + 1:
            return attempt
    raise RuntimeError(f"bytes {first} to {last} failed {ATTEMPTS} times")


def main() -> int:
    name, target = sys.argv[1], Path(sys.argv[2])
    start = time.monotonic()
    artifact = find_artifact(name)
    url, size = signed_url(artifact), artifact["size_in_bytes"]
    file = os.open(target, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
    try:
        with ThreadPoolExecutor(CONNECTIONS) as pool:
            again = sum(pool.map(lambda piece: fetch(url, file, *piece), pieces(size)))
    finally:
        os.close(file)
    duration_sec = time.monotonic() - start
    print(f"{name}: {size // 1_000_000} MB in {duration_sec:.0f} s, {again} pieces fetched again")
    return 0


if __name__ == "__main__":
    sys.exit(main())
