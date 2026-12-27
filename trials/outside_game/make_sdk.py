#!/usr/bin/env python3
"""Puts what a game outside the checkout is compiled against into one folder: the metadata of the engine's crates.

    python3 -B trials/outside_game/make_sdk.py --output <engine folder>/sdk [--profile release] [--static]

The engine library itself lies beside `plana`. Without --static: metadata, macros and, on Windows, the import library.
With --static: every crate in full, built without `prefer-dynamic`, for the program that players get.
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WINDOWS = sys.platform == "win32"
# What a game names in its code (games/*/Cargo.toml).
FOR_GAMES = [
    "plana_ai", "plana_anim", "plana_asset", "plana_core", "plana_engine_library", "plana_gameplay",
    "plana_particles", "plana_physics", "plana_platform", "plana_ui", "plana_water", "plana_world",
]  # fmt: skip


def cargo_json(command: list[str], environment: dict[str, str]) -> list[dict]:
    done = subprocess.run(command, cwd=ROOT, env=os.environ | environment, check=True, stdout=subprocess.PIPE)
    return [json.loads(line) for line in done.stdout.decode().splitlines() if line.startswith("{")]


def closure(names: list[str]) -> set[str]:
    """Ids of the packages that these need when they run, macros with their own needs left out."""
    metadata = cargo_json(["cargo", "metadata", "--locked", "--format-version", "1"], {})[0]
    packages = {package["id"]: package for package in metadata["packages"]}
    nodes = {node["id"]: node for node in metadata["resolve"]["nodes"]}
    waiting = [id for id, package in packages.items() if package["name"] in names]
    found: set[str] = set()
    while waiting:
        package = waiting.pop()
        if package in found:
            continue
        found.add(package)
        if any("proc-macro" in target["kind"] for target in packages[package]["targets"]):
            continue
        for dependency in nodes[package]["deps"]:
            if any(kind["kind"] is None for kind in dependency["dep_kinds"]):
                waiting.append(dependency["pkg"])
    return found


def add_native_libraries(message: dict, output: Path) -> None:
    """The engine library holds the C code that its crates use, but a game's link still names the libraries of it.

    An empty one is enough: a game finds all of it in the engine library. Import libraries go along as they are.
    """
    folders = [Path(path.split("=", 1)[-1]) for path in message["linked_paths"]]
    names = [f"{name.split('=')[-1]}.lib" for name in message["linked_libs"]]
    if "windows_x86_64_msvc" in message["package_id"]:
        names = [file.name for folder in folders for file in folder.glob("*.lib")]
    for name in names:
        found = next((folder / name for folder in folders if (folder / name).is_file()), None)
        if found and "windows_x86_64_msvc" in message["package_id"]:
            shutil.copy2(found, output / name)
        elif found:
            (output / name).write_bytes(b"!<arch>\n")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--profile", default="release")
    parser.add_argument("--static", action="store_true")
    arguments = parser.parse_args()
    environment = {}
    command = ["cargo", "build", "--locked", "--profile", arguments.profile, "--message-format", "json"]
    names = list(FOR_GAMES)
    if arguments.static:
        flags = ["-Cprefer-dynamic=no", *(["-Ctarget-feature=+crt-static"] if WINDOWS else [])]
        environment["CARGO_ENCODED_RUSTFLAGS"] = "\x1f".join(flags)
        names.append("plana_launch")
        command += ["--target-dir", "target/player", "-p", "template_3d", "--features", "template_3d/shipping"]
    needed = closure(names)
    output = arguments.output.resolve()
    shutil.rmtree(output, ignore_errors=True)
    output.mkdir(parents=True)
    externs = {}
    native = output / "native"
    native.mkdir()
    for message in cargo_json(command, environment):
        if message["reason"] == "build-script-executed" and WINDOWS:
            add_native_libraries(message, native)
        if message["reason"] != "compiler-artifact" or message["package_id"] not in needed:
            continue
        target = message["target"]
        is_macro = "proc-macro" in target["kind"]
        if not is_macro and not {"lib", "rlib", "dylib"} & set(target["kind"]):
            continue
        files = [Path(file) for file in message["filenames"]]
        name = target["name"].replace("-", "_")
        if is_macro:
            endings = {".so", ".dll"}
        elif arguments.static:
            endings = {".rlib"}
        elif name == "plana_engine_library":
            endings = {".so", ".dll", ".lib"}
        else:
            endings = {".rmeta"}
        chosen = [file for file in files if file.suffix in endings]
        if not chosen:
            print(f"nothing of {name}: {files}", file=sys.stderr)
        for file in chosen:
            shutil.copy2(file, output / file.name)
        if name in names and chosen:
            externs[name] = next(file.name for file in chosen if file.suffix != ".lib")
    lines = [f"{name}={file}\n" for name, file in sorted(externs.items())]
    (output / "externs.txt").write_text("".join(lines), encoding="utf-8", newline="\n")
    size = sum(file.stat().st_size for file in output.rglob("*") if file.is_file())
    print(f"{output}: {len(list(output.iterdir()))} files, {size / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
