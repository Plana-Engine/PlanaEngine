"""Compares the mixer with the C++ one, sample by sample: see README.md."""

import argparse
import array
import json
import math
import random
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from engines import ROOT, RUST

FILTERS = ROOT / "engine/content/audio/headphones/ku100.filters"
TICKS = 150
# The C++ mixer reaches a new volume by adding small steps, which rounds.
LARGEST_DIFFERENCE = 5e-4


def direction(chance: random.Random) -> str:
    if chance.random() < 0.15:
        return "0 0 0"
    way = [chance.gauss(0, 1) for _ in range(3)]
    length = math.hypot(*way)
    return " ".join(repr(part / length) for part in way)


def random_script(seed: int, sounds: list[Path]) -> str:
    """What a game does with the mixer: every tick some commands, then the frames of the tick.

    What the C++ mixer does differently is left out. While other streams were open, a play with a delay started up to
    480 frames late there, and so did every play while a stream had a direction, a filter or effects: in half of the
    scripts all streams with these play from the first frame on. A play or seek at the end of a sound was lost."""
    chance = random.Random(seed)
    lines: list[str] = []
    open_streams: list[int] = []
    tick_frames = chance.choice([800, 800, 400, 1600, 960, 333])
    has_nodes = chance.random() < 0.5
    for tick in range(TICKS):
        for new in range(100 * tick, 100 * tick + (8 if tick == 0 else 1)):
            if (has_nodes and tick > 0) or len(open_streams) >= 8 or chance.random() < 0.7 * (tick > 0):
                continue
            open_streams.append(new)
            lines.append(f"open {new} {chance.randrange(4)} {chance.choice(sounds)}")
            if has_nodes and chance.random() < 0.5:
                lines.append(f"effects {new}")
            if new % 3 == 0:
                lines.append(f"loop {new}")
            lines.append(f"play {new} 0")
        for stream in list(open_streams):
            loops = stream % 3 == 0
            for command, share in (
                (f"set {stream} {chance.random()} {direction(chance) if has_nodes else '0 0 0'}", 0.4),
                (f"low_pass {stream} {chance.uniform(20, 23000)}", 0.1 * has_nodes),
                (f"pause {stream}", 0.03 * (loops and not has_nodes)),
                (f"play {stream} 0", 0.05 * (loops and not has_nodes)),
                (f"seek {stream} {chance.randrange(4000)}", 0.03 * loops),
            ):
                if chance.random() < share:
                    lines.append(command)
            if chance.random() < 0.02:
                lines.append(f"close {stream}")
                open_streams.remove(stream)
        for command, share in (
            (f"category {chance.randrange(4)} {chance.random()}", 0.05),
            (f"master {chance.uniform(0.2, 1.5)}", 0.03),
            (f"headphones {chance.randrange(2)}", 0.05),
            (f"reverb {chance.uniform(0.1, 4)} {chance.uniform(0, 1)}", 0.1),
        ):
            if chance.random() < share:
                lines.append(command)
        lines.append(f"mix {tick_frames}")
    return "\n".join(lines) + "\n"


def run(program: Path, script: Path, out: Path) -> tuple[array.array, list[str]]:
    result = subprocess.run([program, FILTERS, script, out], capture_output=True, text=True, check=False)
    if result.returncode != 0:
        sys.exit(f"{program} {script}: {result.stderr[-2000:]}")
    samples = array.array("f")
    samples.frombytes(out.read_bytes())
    return samples, result.stdout.splitlines()


def main() -> None:
    arguments = argparse.ArgumentParser(description=__doc__)
    arguments.add_argument("--cpp-content", type=Path, required=True, help="a C++ checkout with cooked games")
    arguments.add_argument("--scripts", type=int, default=200)
    arguments.add_argument("--out", type=Path, default=ROOT / "scratch/compare/audio_runs")
    options = arguments.parse_args()
    out = options.out.resolve()
    out.mkdir(parents=True, exist_ok=True)

    sounds = [path for path in ROOT.glob("engine/content/audio/**/*.wav") if path.stat().st_size > 0]
    for manifest in options.cpp_content.resolve().glob("games/*/content/cooked/asset_manifest.json"):
        assets = json.loads(manifest.read_text())["Assets"].values()
        cooked = [asset["CookedPath"] for asset in assets if isinstance(asset, dict) and asset["Kind"] == "Audio"]
        sounds += [manifest.parent / Path(path).name for path in cooked]
    print(f"{len(sounds)} sounds")

    subprocess.run(["cargo", "build", "--release", "-q", "-p", "plana_compare", "--example", "audio"], check=True)
    programs = {"cpp": ROOT / "scratch/compare/audio", "rust": RUST.parent / "examples/audio"}

    def compare(seed: int) -> tuple[int, float, list[str]]:
        script = out / f"{seed}.txt"
        script.write_text(random_script(seed, sounds))
        (cpp, cpp_state), (rust, rust_state) = (
            run(program, script, out / f"{seed}.{name}") for name, program in programs.items()
        )
        # The C++ cursor of a stream that loops, whose number is one of three, jumps to 0 before the sound does.
        states = zip(cpp_state, rust_state, strict=True)
        problems = [f"{a!r} / {b!r}" for a, b in states if a != b and (a[0] == "c" or int(a.split()[0]) % 3 > 0)]
        largest = max(abs(a - b) for a, b in zip(cpp, rust, strict=True))
        if largest <= LARGEST_DIFFERENCE and not problems:
            for path in out.glob(f"{seed}.*"):
                path.unlink()
        return seed, largest, problems

    with ThreadPoolExecutor() as pool:
        for seed, largest, problems in pool.map(compare, range(options.scripts)):
            if largest > LARGEST_DIFFERENCE or problems:
                print(f"script {seed}: samples differ by up to {largest:.6f}; {len(problems)} states: {problems[:3]}")


if __name__ == "__main__":
    main()
