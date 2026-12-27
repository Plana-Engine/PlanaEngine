"""Plays scenes in the C++ engine, stores the state of the World around every system of some ticks, and has the Rust
engine run each system from the same state. Exits with 1 when a system left something else."""

import argparse
import json
import subprocess
import sys
from pathlib import Path

from engines import with_rust_libraries

HERE = Path(__file__).parent
ROOT = HERE.parents[1]
# The playtest that each sample game is played with, and how many ticks lie between two that are compared.
GAMES = {
    "third_person_sample": ("jump_blocks", 1),
    "first_person_sample": ("knock_crates", 1),
    "horror_sample": ("escape", 6),
}


def make_plan(name: str, cpp: Path) -> dict:
    if name not in GAMES:
        plan = json.loads((HERE / f"scenes/{name}.plan.json").read_text())
        return plan | {"GameContent": str(HERE / "scenes")}
    playtest, every = GAMES[name]
    return {
        "Game": name,
        "GameContent": str(cpp / "games" / name / "content"),
        "Scene": f"game://scenes/{name}.scene.json",
        "Playtest": f"game://playtests/{playtest}.playtest.json",
        "FirstTick": 1,
        "EveryTicks": every,
        "TickCount": 400,
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("names", nargs="*", default=["engine", *GAMES], help="engine or the name of a sample game")
    parser.add_argument("--cpp", type=Path, required=True, help="the checkout of the C++ engine")
    parser.add_argument("--out", type=Path, default=ROOT / "scratch/compare")
    parser.add_argument("--whole-tick", action="store_true", help="compare after the tick only, not after each system")
    parser.add_argument("--recorded", action="store_true", help="compare with the states of the last run")
    options = parser.parse_args()
    cpp = options.cpp.resolve()
    out = options.out.resolve()
    build = ["cargo", "build", "--release", "-p", "plana_compare", "--example", "ticks"]
    subprocess.run(build, cwd=ROOT, check=True)

    differing = []
    for name in options.names:
        plan = make_plan(name, cpp) | {"PerSystem": 0 if options.whole_tick else 1}
        recording = out / f"{name}.jsonl"
        if not options.recorded:
            plan_file = out / f"{name}.plan.json"
            plan_file.write_text(json.dumps(plan))
            with (out / f"{name}.log").open("w") as log:
                play = [str(out / "ticks"), str(cpp / "content"), str(plan_file), str(recording)]
                if subprocess.run(play, cwd=cpp, stdout=log, stderr=log).returncode != 0:
                    sys.exit(f"{name} did not play to its end: {log.name}")
        print(f"== {name}", flush=True)
        ticks = [
            str(ROOT / "target/release/examples/ticks"),
            name,
            str(cpp / "content"),
            plan["GameContent"],
            str(recording),
        ]
        if subprocess.run(ticks, env=with_rust_libraries("release")).returncode != 0:
            differing.append(name)
    if differing:
        sys.exit(f"Different: {', '.join(differing)}")


if __name__ == "__main__":
    main()
