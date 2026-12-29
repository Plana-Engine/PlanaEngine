#!/usr/bin/env python3
"""Times frames and starts of today's Rust engine, of an older Rust commit and of C++ 57eff3a1, in turns.

    python rust_vs_cpp.py build  --before <commit> --after <commit>    (needs no graphics card)
    python rust_vs_cpp.py frames [--scenes crowd_2000 first_person] [--turns 4]
    python rust_vs_cpp.py starts [--turns 4]

Works beside an earlier pc_visit.py, whose C++ build and tools it takes. The Rust engine has had snake_case names and
samples/ since 12-29; this turns its answers into the names that pc_visit.py knows. Result: <work>/rust_vs_cpp.json.
"""

import argparse
import json
import re
import statistics
import sys
import time
from pathlib import Path
from types import SimpleNamespace

import pc_visit
import engines
from engines import Failed, Rust, Window, run
from scenes import SCENES

NUMBERS = ("average_ms", "p50_ms", "p95_ms", "p99_ms", "tick_ms", "gpu_ms")


def snake(name):
    return re.sub(r"(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])", "_", name).lower()


def pascal(name):
    return "".join(part[:1].upper() + part[1:] for part in name.split("_"))


def renamed(value, change, keep=False):
    """With other keys. The names of components, right below `Components`, stay."""
    if isinstance(value, list):
        return [renamed(entry, change) for entry in value]
    if not isinstance(value, dict):
        return value
    return {(key if keep else change(key)): renamed(entry, change, key == "Components") for key, entry in value.items()}


class NewRust(Rust):
    def start_arguments(self, game, scene):
        arguments = ["--game", game] if game else []
        if scene and "://" not in scene:
            scene = self.work / "scenes" / f"{scene}.new_names.scene.json"
        return arguments + (["--scene", scene] if scene else [])


class NewWindow(Window):
    def ask(self, method, params=None):
        return renamed(super().ask(method, renamed(params or {}, snake)), pascal)


def ask(side, game, scene, size, requests, options):
    if not isinstance(side, NewRust):
        return engines.ask(side, game, scene, size, requests, options)[0]
    requests = [(method, renamed(params, snake)) for method, params in requests]
    return [renamed(answer, pascal) for answer in engines.ask(side, game, scene, size, requests, options)[0]]


def write_new_scenes(folder):
    for name in ("crowd", "empty"):
        text = json.dumps(renamed(json.loads((folder / f"{name}.scene.json").read_text(encoding="utf-8")), snake))
        text = text.replace("ual_mannequin.glb/mesh_0", "ual_mannequin.glb/mesh_Mannequin")
        (folder / f"{name}.new_names.scene.json").write_text(text, encoding="utf-8")


def build(visit, options):
    log = visit.work / "logs" / "rust_vs_cpp_git.log"
    git = ["git", "-C", visit.repo, "-c", "core.longpaths=true"]
    for side, commit in zip(visit.sides, (options.before, options.after)):
        if not side.folder.exists():
            run([*git, "fetch", "origin", commit], visit.repo, log, 900)
            run([*git, "worktree", "add", "--detach", side.folder, commit], visit.repo, log, 1800)
        print(f"{side.name}: built in {side.build():.0f} s", flush=True)
        for content in (side.folder / "engine/content", *sorted(side.folder.glob("samples/*/content"))):
            run([side.folder / "target/release" / f"plana_cooker{engines.EXE}", "--content", content], side.folder,
                side.log("cook"), 1800, side.environment)
        print(f"{side.name}: content cooked", flush=True)


def frames(visit, options, result):
    size = pc_visit.FULL if visit.scale == 1 else (320, 180)
    for scene in options.scenes:
        runs = result.setdefault("frames", {})[scene] = {side.name: [] for side in visit.sides}
        for turn in range(options.turns):
            for side in visit.sides if turn % 2 == 0 else reversed(visit.sides):
                requests = pc_visit.frame_requests(f"{side.name}_{scene}" if turn == 0 else "", visit.scale)
                answers = ask(side, *SCENES[scene], size, requests, ["--frame-rate", "240"])
                runs[side.name].append(pc_visit.summarize_frames(answers))
                visit.keep(result)
        for number in NUMBERS:
            show(f"{scene} {number}", {name: [entry[number] for entry in found] for name, found in runs.items()})


def show(what, runs):
    line = []
    for name, values in runs.items():
        values = [value for value in values if value is not None]
        line.append(f"{name} {round(statistics.median(values), 3) if values else None} {values}")
    print(f"{what} | {' | '.join(line)}", flush=True)


def starts(visit, options, result):
    """Seconds until the engine answers, until ten frames were shown, and until the level (not in the Editor) is there."""
    size = ["--width", 1920, "--height", 1080] if visit.scale == 1 else ["--width", 640, "--height", 360]
    for name, game, mode in (("editor", "showcase", "--editor"), ("showcase", "showcase", "--window")):
        runs = result.setdefault("starts", {})[name] = {side.name: [] for side in visit.sides}
        for turn in range(options.turns + 1):
            for side in visit.sides if turn % 2 == 0 else reversed(visit.sides):
                open_window = NewWindow if isinstance(side, NewRust) else Window
                with open_window(side, game, "", size, mode=mode) as window:
                    found = {"answers_s": round(window.ready_sec, 3)}
                    while window.ask("perf_inspect", {"MaxSystems": 0})["FrameWallTimeMs"]["TimedFrames"] < 10:
                        if time.perf_counter() - window.start > 120:
                            raise Failed("no ten frames in 120 s")
                        time.sleep(0.005)
                    found["ten_frames_s"] = round(time.perf_counter() - window.start, 3)
                    if mode == "--window":
                        found["level_s"] = round(window.wait_for_picture(), 3)
                    time.sleep(1.0)
                    found["exit_code"] = window.quit()
                runs[side.name].append(found)
                visit.keep(result)
        for number in ("answers_s", "ten_frames_s", "level_s"):
            if number in runs[visit.sides[0].name][0]:  # The first start of each side fills the caches.
                show(f"start {name} {number}", {side: [run[number] for run in found[1:]] for side, found in runs.items()})


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("what", choices=("build", "frames", "starts"))
    parser.add_argument("--before", default="", help="all 40 digits")
    parser.add_argument("--after", default="", help="all 40 digits")
    parser.add_argument("--scenes", nargs="+", default=["crowd_2000", "first_person"], choices=SCENES)
    parser.add_argument("--turns", type=int, default=4)
    parser.add_argument("--repo", type=Path, default=Path("C:/PlanaEngine"))
    parser.add_argument("--work", type=Path)
    parser.add_argument("--rust", type=Path, help="only this built checkout, for a trial of this script")
    parser.add_argument("--scale", type=float, default=1.0)
    options = parser.parse_args()
    unused = {"cpp": None, "layers": None, "cpp_release": False, "rust_commit": None, "only": None, "crates": []}
    visit = pc_visit.Visit(SimpleNamespace(**vars(options), **unused))
    pc_visit.keep_awake()
    write_new_scenes(visit.work / "scenes")
    new = [NewRust(name, visit.work / name, visit.work, visit.environment) for name in ("rust_before", "rust_after")]
    if options.rust:
        visit.sides = [NewRust("rust_trial", options.rust, visit.work, visit.environment)]
    else:
        visit.sides = [*new, visit.cpp]
    file = visit.work / "rust_vs_cpp.json"
    visit.keep = lambda result: file.write_text(json.dumps(result, indent=1), encoding="utf-8")
    if options.what == "build":
        build(visit, options)
        return
    result = json.loads(file.read_text(encoding="utf-8")) if file.exists() else {}
    {"frames": frames, "starts": starts}[options.what](visit, options, result)
    print("drawn with", {engines.graphics_card(log) for log in (visit.work / "logs").glob("*run_*.log")})


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main()
