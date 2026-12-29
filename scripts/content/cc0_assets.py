"""Downloads CC0 files with a pinned sha256, and writes the README that names where they come from."""

import hashlib
import pathlib
import sys
import urllib.request
from concurrent.futures import ThreadPoolExecutor

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
POLY_HAVEN_FILES = "https://dl.polyhaven.org/file/ph-assets"


def sha256_of(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def download(downloads, name, url, sha256):
    path = downloads / name
    if path.is_file() and sha256_of(path) == sha256:
        return
    print(f"downloading {url}")
    path.parent.mkdir(parents=True, exist_ok=True)
    request = urllib.request.Request(url, headers={"User-Agent": "asset-fetch/1.0"})
    with urllib.request.urlopen(request, timeout=120) as response:
        path.write_bytes(response.read())
    if sha256_of(path) != sha256:
        path.unlink()
        sys.exit(f"{url} no longer has the pinned sha256: look at the new file, then update this script")


def download_all(sources, downloads):
    files = list(dict.fromkeys(file for source in sources for file in source.downloads()))  # Sources may share files.
    with ThreadPoolExecutor(max_workers=8) as pool:
        for _ in pool.map(lambda file: download(downloads, *file), files):
            pass


def write_readme(name, source, directory):
    directory.mkdir(parents=True, exist_ok=True)
    files = "\n".join(f"- {url} (sha256 {sha256})" for _, url, sha256 in source.downloads())
    (directory / "README.md").write_text(
        f"# {name}\n\n"
        f"Source: {source.page()}\n\n"
        f"License: CC0 1.0 (https://creativecommons.org/publicdomain/zero/1.0/)\n\n"
        f"Downloaded by {pathlib.Path(sys.argv[0]).name} from:\n\n{files}\n",
        encoding="utf-8",
        newline="\n",
    )
