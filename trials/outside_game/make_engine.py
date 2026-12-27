#!/usr/bin/env python3
"""Lays out an installed engine in a folder of its own, from what `cargo build --release` made and the cooker cooked.

python3 -B trials/outside_game/make_engine.py --output <engine folder> --slang <folder of a Slang release>
"""

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
WINDOWS = sys.platform == "win32"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--slang", type=Path, required=True)
    parser.add_argument("--redist", type=Path, help="Windows: folder of vcruntime140.dll")
    engine = parser.parse_args()
    output, slang = engine.output.resolve(), engine.slang
    build = ROOT / "target" / "release"
    output.mkdir(parents=True, exist_ok=True)
    for name in ["plana", "plana_cooker", "plana_player"]:
        shutil.copy2(build / (name + (".exe" if WINDOWS else "")), output)
    for library in [*build.glob("std-*.dll"), build / "plana_engine_library.dll", build / "template_3d.dll", *build.glob("libstd-*.so"),
                    build / "libplana_engine_library.so", build / "libtemplate_3d.so"]:  # fmt: skip
        if library.is_file():
            shutil.copy2(library, output)
    listing = subprocess.run(["git", "ls-files", "-z", "content"], cwd=ROOT, check=True, stdout=subprocess.PIPE)
    files = [ROOT / name for name in listing.stdout.decode().split("\0") if name]
    files += [file for file in (ROOT / "content" / "cooked").rglob("*") if file.is_file()]
    shaders = ROOT / "engine" / "render" / "shaders"
    pairs = [(file, output / file.relative_to(ROOT)) for file in files]
    pairs += [(file, output / "shaders" / file.relative_to(shaders)) for file in shaders.rglob("*") if file.is_file()]
    for folder in ["bin", *([] if WINDOWS else ["lib"])]:
        pairs += [
            (file, output / "slang" / folder / file.name) for file in (slang / folder).glob("*") if file.is_file()
        ]
    for source, target in pairs:
        target.parent.mkdir(parents=True, exist_ok=True)
        if not target.exists() or target.stat().st_mtime != source.stat().st_mtime:
            shutil.copy2(source, target)
    subprocess.run([sys.executable, "-B", HERE / "make_sdk.py", "--output", output / "sdk"], check=True)
    toolchain = (ROOT / "rust-toolchain.toml").read_text(encoding="utf-8").split('channel = "')[1].split('"')[0]
    (output / "sdk" / "rust_version.txt").write_text(toolchain, encoding="utf-8")
    if WINDOWS:
        (output / "sdk" / "flags.txt").write_text(
            "-Clinker=rust-lld\n-Lnative={engine}\\sdk\\native\n", encoding="utf-8"
        )
        for library in engine.redist.glob("vcruntime140*.dll"):
            shutil.copy2(library, output)
    print(f"{output}: {sum(file.stat().st_size for file in output.rglob('*') if file.is_file()) / 1e6:.0f} MB")


if __name__ == "__main__":
    main()
