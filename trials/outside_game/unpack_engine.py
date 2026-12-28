#!/usr/bin/env python3
"""Lays out what build_release.py wrote as an installed engine with the tools for games with code, without a sample.

python -B trials/outside_game/unpack_engine.py --release <folder> --output <engine folder> [--without content cooked]
"""

import argparse
import json
import tarfile
from pathlib import Path


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--release", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--without", nargs="*", default=[], help="packs to leave out")
    options = parser.parse_args()
    manifest = json.loads((options.release / "manifest.json").read_text(encoding="utf-8"))
    samples = {pack for product in manifest["products"] if "game" in product for pack in product["packs"]}
    for pack in manifest["packs"]:
        if pack["name"] not in samples and pack["name"] not in options.without:
            archive = options.release / pack["archive"]["file_name"]
            with tarfile.open(archive) as tar:
                tar.extractall(options.output)
            print(f"{pack['name']}: {archive.stat().st_size / 1e6:.0f} MB to download")


if __name__ == "__main__":
    main()
