"""Builds cpp/oracle.cpp against a checkout of the C++ engine that is built as headless-debug."""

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


def main() -> None:
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument("cpp", type=Path)
    arguments.add_argument("--out", type=Path, default=HERE.parents[1] / "scratch/compare")
    options = arguments.parse_args()
    engine = options.cpp.resolve()
    build = engine / "build/headless-debug"
    out = options.out.resolve()
    out.mkdir(parents=True, exist_ok=True)

    libraries = [f"plana_{game}_lib" for game in GAMES]
    run(["ninja", "bin/plana_showcase", *libraries], build)
    # The runtime sees every module, so its flags compile the program too.
    commands = json.loads((build / "compile_commands.json").read_text())
    compile_command = next(entry["command"] for entry in commands if entry["file"].endswith("RuntimeScene.cpp"))
    compiler = shlex.split(compile_command.replace(" -Werror", ""))
    compiler[compiler.index("-o") + 1] = str(out / "oracle.o")
    compiler[compiler.index("-c") + 1] = str(HERE / "cpp/oracle.cpp")
    compiler += ["-fno-access-control", f"-I{engine}", *(f"-I{engine}/games/{game}/include" for game in GAMES)]
    run(compiler, build)

    printed = subprocess.run(
        ["ninja", "-t", "commands", "bin/plana_showcase"], cwd=build, capture_output=True, text=True, check=True
    ).stdout
    linker = shlex.split(re.split(r"&&", printed.strip().splitlines()[-1])[1])
    linker[linker.index("-o") + 1] = str(out / "oracle")
    linker = [str(out / "oracle.o") if "GameMain.cpp.o" in word else word for word in linker]
    last_object = max(place for place, word in enumerate(linker) if word.endswith(".o"))
    linker[last_object + 1 : last_object + 1] = [
        # Uuid::NewRandom is replaced, so that both programs make the same "random" UUIDs.
        "-Wl,--allow-multiple-definition",
        *(f"lib/lib{library}.a" for library in libraries),
    ]
    run(linker, build)
    print(out / "oracle")


if __name__ == "__main__":
    main()
