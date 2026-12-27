"""Builds cpp/oracle.cpp against a checkout of the C++ engine that is configured as headless-debug; with --levels,
cpp/levels.cpp; with --pose, cpp/pose.cpp and cpp/animation.cpp; with --modules, cpp/modules.cpp; with --speed, --pictures, --ticks or --audio,
cpp/speed.cpp, cpp/pictures.cpp, cpp/ticks.cpp or cpp/audio.cpp against one that is configured as headless-release."""

import argparse
import json
import re
import shlex
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).parent
GAMES = ("showcase", "first_person_sample", "horror_sample", "template_3d", "third_person_sample")


def run(command: list[str], folder: Path) -> None:
    result = subprocess.run(command, cwd=folder, capture_output=True, text=True)
    if result.returncode != 0:
        sys.exit(result.stderr[:8000] or result.stdout[-8000:])


def build_small(engine: Path, out: Path, name: str, preset: str, source: str, modules: tuple[str, ...]) -> None:
    """Builds cpp/<name>.cpp with the flags of `source` and links it with `modules` only, not the whole engine."""
    build = engine / "build" / preset
    run(["ninja", *(f"plana_{module}" for module in modules)], build)
    commands = json.loads((build / "compile_commands.json").read_text())
    compile_command = next(entry["command"] for entry in commands if entry["file"].endswith(source))
    words = shlex.split(compile_command)
    words[words.index("-o") + 1] = str(out / f"{name}.o")
    words[words.index("-c") + 1] = str(HERE / f"cpp/{name}.cpp")
    folders = [f"-I{engine}/engine/{module}/include" for module in modules]
    run([*(word for word in words if word != "-Werror"), *folders], build)
    printed = subprocess.run(
        ["ninja", "-t", "commands", "bin/plana_showcase"], cwd=build, capture_output=True, text=True, check=True
    ).stdout
    link = shlex.split(printed.strip().splitlines()[-1])
    own = {"lib/libminiaudio_backend.a", *(f"lib/libplana_{module}.a" for module in modules)}
    others = [
        word
        for word in link
        if word.startswith(("-l", "-Wl,-rpath")) or (re.search(r"\.(a|so[.\d]*)$", word) and not word.startswith("lib/"))
    ]
    compiler = [word for word in words[:2] if not word.startswith("-")]
    libraries = [word for word in dict.fromkeys(link) if word in own]
    # Uuid::NewRandom is replaced, so that both programs make the same "random" UUIDs.
    options = ["-Wl,--allow-multiple-definition", "-Wl,--start-group", *libraries, "-Wl,--end-group", *others]
    run([*compiler, str(out / f"{name}.o"), "-o", str(out / name), *options], build)
    print(out / name)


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
    arguments.add_argument("--pose", action="store_true")
    arguments.add_argument("--modules", action="store_true")
    arguments.add_argument("--pictures", action="store_true")
    arguments.add_argument("--levels", action="store_true")
    arguments.add_argument("--ticks", action="store_true")
    arguments.add_argument("--audio", action="store_true")
    options = arguments.parse_args()
    engine = options.cpp.resolve()
    out = options.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    if options.speed:
        modules = ("world", "platform", "core")
        build_small(engine, out, "speed", "headless-release", "world/src/World.cpp", modules)
        return
    if options.pictures:
        modules = ("render", "rhi", "asset", "platform", "core")
        build_small(engine, out, "pictures", "headless-release", "render/src/ProceduralGeometry.cpp", modules)
        # What the models are cooked to is the same in both versions, the shaders are not.
        content = out / "content_cpp"
        content.mkdir(exist_ok=True)
        for name, target in (("shaders", engine / "content/shaders"), ("cooked", out / "content/cooked")):
            (content / name).unlink(missing_ok=True)
            (content / name).symlink_to(target)
        return
    if options.pose:
        modules = ("anim", "weather", "world", "asset", "platform", "core")
        for name in ("pose", "animation"):
            build_small(engine, out, name, "headless-debug", "anim/src/TwoBoneIk.cpp", modules)
        return
    if options.modules:
        modules = ("net", "particles", "world", "platform", "core")
        build_small(engine, out, "modules", "headless-debug", "world/src/World.cpp", modules)
        return
    if options.audio:
        modules = ("audio", "asset", "platform", "core")
        build_small(engine, out, "audio", "headless-release", "audio/src/AudioEngine.cpp", modules)
        return
    if options.levels:
        build_with_games(engine, engine / "build/headless-debug", out, "levels")
    elif options.ticks:
        build_with_games(engine, engine / "build/headless-release", out, "ticks")
    else:
        build_with_games(engine, engine / "build/headless-debug", out, "oracle")


if __name__ == "__main__":
    main()
