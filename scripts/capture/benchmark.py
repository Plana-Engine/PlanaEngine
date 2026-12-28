#!/usr/bin/env python3
"""The 1080p 60 FPS gates (docs/ROADMAP.md, "공통 성능 게이트 기준"): draws heavy scenes without a window with the
release build and fails where the average frame is too slow, on the CPU's clock or on the graphics card.

    cargo build --release
    python scripts/capture/benchmark.py              # all of them
    python scripts/capture/benchmark.py pbr escape

- pbr: a colonnade of 256 glTF models with sun shadows, sky light and post processing
- toon: the look-dev characters with outlines, spring bones and depth of field
- escape: the whole playtest of the escape level of the showcase, then its checkpoint

The numbers count only on the reference PC and only between equal builds, scenes and sizes.
"""

import argparse
import json
import subprocess
import sys
from pathlib import Path
from typing import NamedTuple

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, str(REPO_ROOT / "scripts" / "dev"))
from built_program import find_built_program, profile_of  # noqa: E402

COLONNADE = REPO_ROOT / "scratch" / "benchmark" / "colonnade.scene.json"
# Frames before the measured ones: shaders are compiled, and models and textures go to the graphics card.
WARMUP_FRAMES = 30


class Measurement(NamedTuple):
    """Commands to run, and what they must have drawn to count."""

    name: str
    setup: list
    commands: list
    least_instances: int


class Benchmark(NamedTuple):
    arguments: list
    measurements: list


def colonnade():
    """A camera, a sun and 16 x 16 pillars of the PBR test kit."""
    entities = [
        {
            "Name": "BenchCamera",
            "Components": {
                "Camera": {"IsActive": True},
                "Projection": {"FovYDeg": 60.0, "NearPlaneM": 0.1, "FarPlaneM": 1000.0},
                "Exposure": {"Ev100": 14.5},
                "Transform": {"Position": [0.0, 7.5, -22.0], "Rotation": [-22.5, 180.0, 0.0]},
            },
        },
        {
            "Name": "BenchSunAndSky",
            "Components": {
                "Transform": {"Rotation": [-51.4618, -123.1785, 0.0]},
                "DirectionalLight": {
                    "Color": [1.0, 0.96, 0.89],
                    "IlluminanceLux": 100000.0,
                    "ShadowCascadeCount": 4,
                    "ShadowMaxDistanceM": 85.0,
                    "ShadowNormalBiasM": 0.025,
                },
                "Environment": {
                    "SkyZenithColor": [0.09, 0.26, 0.68],
                    "SkyHorizonColor": [0.58, 0.75, 0.95],
                    "GroundColor": [0.15, 0.14, 0.13],
                    "SkyLuminanceNits": 27800.0,
                },
            },
        },
        {
            "Name": "BenchFloor",
            "Components": {
                "Mesh": {"MeshAssetPath": "engine://primitives/plane"},
                "MaterialOverride": {
                    "MaterialAssetPath": "engine://materials/checker",
                    "TintColor": [0.82, 0.84, 0.86, 1.0],
                    "UvScale": [24.0, 24.0],
                },
                "Transform": {"Scale": [80.0, 1.0, 80.0]},
            },
        },
    ]
    for row in range(16):
        for column in range(16):
            place = [(column - 7.5) * 2.8, 0.0, (row - 7.5) * 2.8]
            entities.append(
                {
                    "Name": f"Pillar_{column}_{row}",
                    "Components": {
                        "Mesh": {"MeshAssetPath": "engine://models/pbr_test_kit/pbr_test_kit.gltf"},
                        "Transform": {"Position": place},
                    },
                }
            )
    return {"SchemaVersion": 5, "SceneName": "benchmark_colonnade", "Entities": entities}


def drawn_frames(count):
    """A longer step draws only its last frames."""
    return [("sim_step", {"Frames": 1})] * count


def scene_benchmark(scene, frames, least_instances):
    # tools/playtest/content holds the close-up of a character.
    arguments = ["--game-content-root", str(REPO_ROOT / "tools" / "playtest" / "content"), "--scene", scene]
    return Benchmark(
        arguments, [Measurement(scene, drawn_frames(WARMUP_FRAMES), drawn_frames(frames), least_instances)]
    )


def benchmarks_of(name, frames):
    if name == "pbr":
        return [scene_benchmark(str(COLONNADE), frames, 512)]
    if name == "toon":
        scenes = (
            "engine://scenes/lookdev_day.scene.json",
            "engine://scenes/lookdev_night.scene.json",
            "game://scenes/character_closeup.scene.json",
        )
        return [scene_benchmark(scene, frames, 100) for scene in scenes]
    playtest = ("playtest_run", {"Path": "game://playtests/escape.playtest.json"})
    checkpoint = ("world_send_request", {"Type": "LoadGameRequest", "Fields": {"Slot": "checkpoint"}})
    measurements = [
        Measurement("showcase: escape playtest", drawn_frames(WARMUP_FRAMES), [playtest], 1),
        Measurement("showcase: escape checkpoint", [checkpoint, *drawn_frames(WARMUP_FRAMES)], drawn_frames(frames), 1),
    ]
    return [Benchmark(["--game", "showcase", "--scene", "game://scenes/escape.scene.json"], measurements)]


def requests_of(benchmark):
    """For each measurement its setup, the numbers before it, its commands, and the numbers after it."""
    calls = []
    for measurement in benchmark.measurements:
        calls += [*measurement.setup, ("perf_reset", {}), ("perf_inspect", {})]
        calls += [*measurement.commands, ("perf_inspect", {}), ("engine_state", {"Part": "render"})]
    return [
        {"jsonrpc": "2.0", "id": number, "method": method, "params": params}
        for number, (method, params) in enumerate(calls)
    ]


def results_of(benchmark, answers):
    """[(measurement, numbers before, numbers after, what the renderer drew)]"""
    results, place = [], 0
    for measurement in benchmark.measurements:
        before = place + len(measurement.setup) + 1
        after = before + len(measurement.commands) + 1
        results.append((measurement, answers[before], answers[after], answers[after + 1]))
        place = after + 2
    return results


def run(plana, benchmark, size, folder):
    """The answers of the program, in the order of the requests."""
    requests = requests_of(benchmark)
    folder.mkdir(parents=True, exist_ok=True)
    request_file = folder / "requests.jsonl"
    request_file.write_text("".join(json.dumps(request) + "\n" for request in requests), encoding="utf-8")
    command = [str(plana), "--render", "--no-hot-reload", *benchmark.arguments]
    command += ["--width", str(size[0]), "--height", str(size[1])]
    done = subprocess.run(
        [*command, "--rpc-file", str(request_file)],
        cwd=REPO_ROOT,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
    )
    answers = [json.loads(line) for line in done.stdout.splitlines() if line.startswith("{")]
    for request, answer in zip(requests, answers, strict=False):
        if "error" in answer:
            raise RuntimeError(f"{request['method']}: {answer['error']['message']}")
    if done.returncode != 0 or len(answers) != len(requests):
        raise RuntimeError(f"plana ended with code {done.returncode}\n{done.stderr[-2000:]}")
    return [answer["result"] for answer in answers]


def judge(result, least_fps, most_gpu_ms):
    """(a line of numbers, what is wrong with them)"""
    measurement, before, after, drawn = result
    before_times, after_times = before["FrameWallTimeMs"], after["FrameWallTimeMs"]
    frames = after_times["TimedFrames"] - before_times["TimedFrames"]
    frame_ms = (after_times["TotalMs"] - before_times["TotalMs"]) / max(frames, 1)
    fps = 1000.0 / max(frame_ms, 1e-3)
    gpu_ms = after["Gpu"].get("FrameTimeMs")
    gpu = "no GPU time" if gpu_ms is None else f"GPU {gpu_ms:.2f} ms"
    line = (
        f"{measurement.name}: {frames} frames, {frame_ms:.2f} ms ({fps:.0f} FPS), "
        f"p99 {after_times['RecentP99Ms']:.2f} ms, {gpu}, tick {after['Ticks']['AvgTickMs']:.2f} ms, "
        f"{drawn['Instances']} instances"
    )
    problems = []
    if drawn["Instances"] < measurement.least_instances:
        problems.append(f"it drew {drawn['Instances']} instances, not the {measurement.least_instances} it is about")
    if fps < least_fps:
        problems.append(f"{fps:.1f} FPS is below {least_fps:g}")
    if most_gpu_ms > 0 and gpu_ms is None:
        problems.append("the graphics card gives no times (--max-gpu-ms 0 goes without)")
    elif most_gpu_ms > 0 and gpu_ms > most_gpu_ms:
        problems.append(f"{gpu_ms:.2f} ms on the graphics card is above {most_gpu_ms:g}")
    return line, problems


def find_release_build():
    program, why_not = find_built_program(profile="release")
    if program is not None and profile_of(program) != "release":
        return None, "there is no release build: cargo build --release"
    return program, why_not


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    names = ["pbr", "toon", "escape"]
    parser.add_argument("benchmarks", nargs="*", metavar="benchmark", help=f"{', '.join(names)} (default: all)")
    parser.add_argument("--plana", type=Path, help="the program to run (default: the release build)")
    parser.add_argument("--frames", type=int, default=180, help="measured frames of a scene (default 180)")
    parser.add_argument("--width", type=int, default=1920)
    parser.add_argument("--height", type=int, default=1080)
    parser.add_argument("--min-fps", type=float, default=60.0, help="least average (default 60)")
    parser.add_argument(
        "--max-gpu-ms",
        type=float,
        default=6.0,
        help="most time of a frame on the graphics card, 0: any (default 6, as an RTX 4060 is 2.5 to 3 times slower)",
    )
    args = parser.parse_args(argv)
    unknown = set(args.benchmarks) - set(names)
    if unknown:
        parser.error(f"no benchmark is called {', '.join(sorted(unknown))}; there are {', '.join(names)}")

    plana, why_not = (args.plana, None) if args.plana else find_release_build()
    if plana is None:
        print(f"benchmark: {why_not}", file=sys.stderr)
        return 2
    COLONNADE.parent.mkdir(parents=True, exist_ok=True)
    COLONNADE.write_text(json.dumps(colonnade()), encoding="utf-8")
    failed = 0
    for name in args.benchmarks or names:
        for benchmark in benchmarks_of(name, args.frames):
            try:
                answers = run(plana, benchmark, (args.width, args.height), COLONNADE.parent)
            except RuntimeError as error:
                failed += 1
                print(f"FAIL {name}: {error}")
                continue
            for result in results_of(benchmark, answers):
                line, problems = judge(result, args.min_fps, args.max_gpu_ms)
                failed += bool(problems)
                print(f"{'FAIL' if problems else 'PASS'} {line}", *problems, sep="\n     ", flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
