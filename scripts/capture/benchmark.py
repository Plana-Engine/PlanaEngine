#!/usr/bin/env python3
"""The performance gate of docs/ROADMAP.md, on the reference PC at the end of a Stage: draws the look-dev scenes and the
first scene of each game without a window, plays the games' playtests, and fails when frames take too long.

    python scripts/capture/benchmark.py                        # every scene and game
    python scripts/capture/benchmark.py lookdev_day horror_sample

It runs the `plana` of `cargo build --release`. The names of the slowest systems and passes: `perf_inspect`.
"""

import argparse
import json
import os
import subprocess
import sys
from statistics import median

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "dev"))
from built_program import REPO_ROOT, find_built_program  # noqa: E402

LOOKDEV_SCENES = ("lookdev_day", "lookdev_night")
LONGEST_FRAME_MS = 1000 / 60
# 1080p at 60 FPS on an RTX 4060, as measured on the RTX 5080 of the reference PC.
LONGEST_GPU_MS = 6.0
SAMPLES = 9


def games():
    folder = os.path.join(REPO_ROOT, "games")
    return sorted(
        name for name in os.listdir(folder) if os.path.isfile(os.path.join(folder, name, "plana_project.json"))
    )


def playtests(game):
    folder = os.path.join(REPO_ROOT, "games", game, "content", "playtests")
    names = sorted(os.listdir(folder)) if os.path.isdir(folder) else []
    return [f"game://playtests/{name}" for name in names if name.endswith(".playtest.json")]


def requests(played, frames, warmup_frames):
    """Looks at the times after the warm-up, after each sample of the scene and after each playtest."""
    look = ("perf_inspect", {})
    calls = [("sim_step", {"Frames": warmup_frames}), look]
    calls += [("sim_step", {"Frames": max(1, frames // SAMPLES)}), look] * SAMPLES
    for playtest in played:
        calls += [("playtest_run", {"Path": playtest}), look]
    return [
        {"jsonrpc": "2.0", "id": at, "method": method, "params": params} for at, (method, params) in enumerate(calls)
    ]


def average_frame_ms(before, after):
    before, after = before["FrameWallTimeMs"], after["FrameWallTimeMs"]
    return (after["TotalMs"] - before["TotalMs"]) / (after["TimedFrames"] - before["TimedFrames"])


def measure(looks):
    """What was measured -> (milliseconds, the most it may take), from the answers of `perf_inspect`."""
    samples = looks[1 : SAMPLES + 1]
    times = {
        "scene, frame": (average_frame_ms(looks[0], samples[-1]), LONGEST_FRAME_MS),
        "scene, GPU": (median(look["Gpu"]["FrameTimeMs"] for look in samples), LONGEST_GPU_MS),
    }
    for before, after in zip(looks[SAMPLES:], looks[SAMPLES + 1 :], strict=False):
        times["playtest, frame"] = (average_frame_ms(before, after), LONGEST_FRAME_MS)
    return times


def run(program, name, args):
    is_game = name not in LOOKDEV_SCENES
    what = ["--game", name] if is_game else ["--scene", f"engine://scenes/{name}.scene.json"]
    calls = requests(playtests(name) if is_game else [], args.frames, args.warmup_frames)
    folder = os.path.join(REPO_ROOT, "scratch", "benchmark")
    os.makedirs(folder, exist_ok=True)
    request_file = os.path.join(folder, f"{name}.jsonl")
    with open(request_file, "w", encoding="utf-8", newline="\n") as handle:
        handle.writelines(json.dumps(call) + "\n" for call in calls)
    size = ["--width", str(args.width), "--height", str(args.height)]
    command = [program, *what, "--render", "--no-hot-reload", *size, "--rpc-file", request_file]
    result = subprocess.run(command, stdout=subprocess.PIPE, text=True, encoding="utf-8")
    if result.returncode != 0:
        sys.exit(f"{name}: plana ended with exit code {result.returncode}")
    answers = [json.loads(line)["result"] for line in result.stdout.splitlines()]
    return measure([answer for call, answer in zip(calls, answers, strict=True) if call["method"] == "perf_inspect"])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    names = [*LOOKDEV_SCENES, *games()]
    parser.add_argument("names", nargs="*", metavar="name", help=f"what to measure: {', '.join(names)} (default: all)")
    parser.add_argument("--frames", type=int, default=180, help="measured frames of each scene")
    parser.add_argument("--warmup-frames", type=int, default=60, help="frames before them, which load and compile")
    parser.add_argument("--width", type=int, default=1920)
    parser.add_argument("--height", type=int, default=1080)
    args = parser.parse_args()
    for name in args.names:
        if name not in names:
            parser.error(f"unknown name '{name}' (choose from {', '.join(names)})")
    program, why_not = find_built_program(profile="release")
    if program is None:
        sys.exit(why_not)
    if os.path.basename(os.path.dirname(program)) != "release":
        sys.exit("there is no release build to measure; build it first (cargo build --release)")

    too_long = False
    for name in args.names or names:
        for what, (time_ms, longest_ms) in run(program, name, args).items():
            too_long |= time_ms > longest_ms
            verdict = "TOO LONG" if time_ms > longest_ms else "ok"
            print(f"{name}: {what} {time_ms:.2f} ms (at most {longest_ms:.2f}) {verdict}", flush=True)
    sys.exit(1 if too_long else 0)


if __name__ == "__main__":
    main()
