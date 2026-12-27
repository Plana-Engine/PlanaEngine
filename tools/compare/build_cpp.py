"""Builds cpp/oracle.cpp against a checkout of the C++ engine that is configured as headless-debug; with --speed or
--ticks, cpp/speed.cpp or cpp/ticks.cpp against one that is configured as headless-release."""

import argparse
import json
import re
import shlex
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).parent
GAMES = ("showcase", "first_person_sample", "horror_sample", "third_person_sample")


def run(command: list[str], folder: Path) -> None:
    result = subprocess.run(command, cwd=folder, capture_output=True, text=True)
    if result.returncode != 0:
        sys.exit(result.stderr[:8000] or result.stdout[-8000:])


def build_speed(engine: Path, out: Path) -> None:
    build = engine / "build/headless-release"
    run(["ninja", "plana_world"], build)
    commands = json.loads((build / "compile_commands.json").read_text())
    compile_command = next(entry["command"] for entry in commands if entry["file"].endswith("world/src/World.cpp"))
    words = shlex.split(compile_command)
    words[words.index("-o") + 1] = str(out / "speed.o")
    words[words.index("-c") + 1] = str(HERE / "cpp/speed.cpp")
    run([word for word in words if word != "-Werror"], build)
    # Only the libraries under the world, from the link of the whole engine.
    printed = subprocess.run(
        ["ninja", "-t", "commands", "bin/plana_showcase"], cwd=build, capture_output=True, text=True, check=True
    ).stdout
    link = shlex.split(printed.strip().splitlines()[-1])
    own = {"lib/libplana_world.a", "lib/libplana_platform.a", "lib/libplana_core.a"}
    others = [word for word in link if word.startswith("-l") or (word.endswith(".a") and not word.startswith("lib/"))]
    compiler = [word for word in words[:2] if not word.startswith("-")]
    libraries = [word for word in dict.fromkeys(link) if word in own]
    run([*compiler, str(out / "speed.o"), "-o", str(out / "speed"), *libraries, *others], build)
    print(out / "speed")


def build_with_games(engine: Path, build: Path, out: Path, program: str) -> None:
    libraries = [f"plana_{game}_lib" for game in GAMES]
    run(["ninja", "plana_agent", "plana_runtime", *libraries], build)
    # The runtime sees every module, so its flags compile the program too.
    commands = json.loads((build / "compile_commands.json").read_text())
    compile_command = next(entry["command"] for entry in commands if entry["file"].endswith("RuntimeScene.cpp"))
    compiler = shlex.split(compile_command.replace(" -Werror", ""))
    compiler[compiler.index("-o") + 1] = str(out / f"{program}.o")
    compiler[compiler.index("-c") + 1] = str(HERE / f"cpp/{program}.cpp")
    includes = ["", "engine/agent/include", "engine/runtime/src", *(f"games/{game}/include" for game in GAMES)]
    compiler += ["-fno-access-control", *(f"-I{engine / folder}" for folder in includes)]
    run(compiler, build)

    printed = subprocess.run(
        ["ninja", "-t", "commands", "bin/plana_showcase"], cwd=build, capture_output=True, text=True, check=True
    ).stdout
    linker = shlex.split(re.split(r"&&", printed.strip().splitlines()[-1])[1])
    linker[linker.index("-o") + 1] = str(out / program)
    # The Editor takes as long to build as the rest, and neither program uses it.
    unused = {f"lib/libplana_{name}.a" for name in ("editor_lib", "cli_lib", "launch")}
    linker = [word for word in linker if word not in unused]
    linker = [str(out / f"{program}.o") if "GameMain.cpp.o" in word else word for word in linker]
    last_object = max(place for place, word in enumerate(linker) if word.endswith(".o"))
    linker[last_object + 1 : last_object + 1] = [
        # Uuid::NewRandom is replaced, so that both programs make the same "random" UUIDs.
        "-Wl,--allow-multiple-definition",
        *(f"lib/lib{library}.a" for library in libraries),
    ]
    run(linker, build)
    print(out / program)


def main() -> None:
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument("cpp", type=Path)
    arguments.add_argument("--out", type=Path, default=HERE.parents[1] / "scratch/compare")
    arguments.add_argument("--speed", action="store_true")
    arguments.add_argument("--ticks", action="store_true")
    options = arguments.parse_args()
    engine = options.cpp.resolve()
    out = options.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    if options.speed:
        build_speed(engine, out)
        return
    if options.ticks:
        build_with_games(engine, engine / "build/headless-release", out, "ticks")
    else:
        build_with_games(engine, engine / "build/headless-debug", out, "oracle")


if __name__ == "__main__":
    main()
