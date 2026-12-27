#!/usr/bin/env python3
"""Puts the Rust compiler into one folder without rustup: rustc, cargo and std, as static.rust-lang.org has them.

    python3 -I trials/outside_game/get_rust.py --output <engine folder>/rust --version 1.101.0
"""

import argparse
import hashlib
import shutil
import sys
import tarfile
import tempfile
import time
import urllib.request
from pathlib import Path

TARGET = "x86_64-pc-windows-msvc" if sys.platform == "win32" else "x86_64-unknown-linux-gnu"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--version", required=True)
    options = parser.parse_args()
    output = options.output.resolve()
    shutil.rmtree(output, ignore_errors=True)
    downloaded = 0
    download_sec = unpack_sec = 0.0
    with tempfile.TemporaryDirectory() as folder:
        for part in ["rustc", "cargo", "rust-std"]:
            name = f"{part}-{options.version}-{TARGET}"
            url = f"https://static.rust-lang.org/dist/{name}.tar.xz"
            start = time.time()
            data = urllib.request.urlopen(url).read()
            expected = urllib.request.urlopen(url + ".sha256").read().decode().split()[0]
            download_sec += time.time() - start
            if hashlib.sha256(data).hexdigest() != expected:
                sys.exit(f"{url}: wrong SHA256")
            downloaded += len(data)
            start = time.time()
            archive = Path(folder) / "archive.tar.xz"
            archive.write_bytes(data)
            with tarfile.open(archive) as files:
                files.extractall(folder, filter="data")
            component = f"rust-std-{TARGET}" if part == "rust-std" else part
            shutil.copytree(Path(folder) / name / component, output, dirs_exist_ok=True)
            unpack_sec += time.time() - start
    shutil.rmtree(output / "share" / "doc", ignore_errors=True)
    size = sum(file.stat().st_size for file in output.rglob("*") if file.is_file())
    print(f"{output}: download {downloaded / 1e6:.0f} MB in {download_sec:.0f} s, "
          f"unpacked {size / 1e6:.0f} MB in {unpack_sec:.0f} s")  # fmt: skip


if __name__ == "__main__":
    main()
