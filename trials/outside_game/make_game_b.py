#!/usr/bin/env python3
"""Way B: makes a game of make_game.py one that compiles the engine from its source, together with the program.

python3 -B trials/outside_game/make_game_b.py --game <game folder> --source <folder of the engine's source>
"""

import argparse
import re
from pathlib import Path

NAMED = {
    "core": "engine/core", "engine_library": "engine/engine_library", "gameplay": "engine/gameplay",
    "world": "engine/world",
}  # fmt: skip


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game", type=Path, required=True)
    parser.add_argument("--source", type=Path, required=True)
    options = parser.parse_args()
    game, source = options.game.resolve(), options.source.resolve()
    manifest = (game / "Cargo.toml").read_text(encoding="utf-8")
    manifest += "".join(f'plana_{name} = {{ path = "{(source / path).as_posix()}" }}\n' for name, path in NAMED.items())
    profiles = re.search(
        r"^\[profile\.dev\].*?(?=^\[workspace)", (source / "Cargo.toml").read_text(encoding="utf-8"), re.S | re.M
    )
    manifest += '\n[workspace]\nmembers = ["program"]\n\n' + profiles[0]
    (game / "Cargo.toml").write_text(manifest, encoding="utf-8", newline="\n")
    program = game / "program"
    (program / "src").mkdir(parents=True, exist_ok=True)
    (program / "Cargo.toml").write_text(f"""[package]
name = "program"
version = "0.1.0"
edition = "2024"

[[bin]]
name = "plana"
path = "src/main.rs"

[dependencies]
plana_cli = {{ package = "plana", path = "{(source / 'tools/cli').as_posix()}" }}
plana_core = {{ path = "{(source / 'engine/core').as_posix()}" }}
plana_platform = {{ path = "{(source / 'engine/platform').as_posix()}" }}
""", encoding="utf-8", newline="\n")  # fmt: skip
    (program / "src" / "main.rs").write_bytes((source / "tools/cli/src/main.rs").read_bytes())
    config = (source / ".cargo" / "config.toml").read_text(encoding="utf-8")
    toolchain = f'{{ value = "{(source / "engine/platform/sdl.cmake").as_posix()}" }}'
    config = re.sub(r"CMAKE_TOOLCHAIN_FILE = .*", lambda _: f"CMAKE_TOOLCHAIN_FILE = {toolchain}", config)
    (game / ".cargo").mkdir(exist_ok=True)
    (game / ".cargo" / "config.toml").write_text(config, encoding="utf-8", newline="\n")
    (game / "Cargo.lock").write_bytes((source / "Cargo.lock").read_bytes())
    (game / "rust-toolchain.toml").write_bytes((source / "rust-toolchain.toml").read_bytes())


if __name__ == "__main__":
    main()
