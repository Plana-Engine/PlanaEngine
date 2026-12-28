#!/usr/bin/env python3
"""The 1080p 60 FPS gates (docs/ROADMAP.md, "공통 성능 게이트 기준"): draws heavy scenes without a window with the
release build and fails where the average frame is too slow, on the CPU's clock or on the graphics card.

    cargo build --release
    python scripts/capture/benchmark.py              # all of them
    python scripts/capture/benchmark.py pbr escape
    python scripts/capture/benchmark.py showcase/water --before origin/main

- pbr: a colonnade of 256 glTF models with sun shadows, sky light and post processing
- toon: the look-dev characters with outlines, spring bones and depth of field
- escape: the whole playtest of the escape level of the showcase, then its checkpoint
- <game>/<scene>: any scene of a game, such as showcase/water or showcase/explosion/night

With --before it judges nothing but tells what this checkout changed since that commit: it builds the commit in the
worktree benchmark_before, runs both in turns, and shows frame times, passes and GPU memory side by side. Where the
rounds of both sides overlap, the change is noise.

The numbers count only on the reference PC and only between equal builds, scenes and sizes.
"""

import argparse
import json
import statistics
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
# Of a comparison. Even, so that each side runs first equally often: the second finds a warmer graphics card.
ROUNDS = 4
# In a comparison the graphics card's times, which are of one frame only, are read once in so many frames.
FRAMES_PER_SAMPLE = 10
LISTED_CHANGES = 8


class Measurement(NamedTuple):
    """Commands to run, and what they must have drawn to count."""

    name: str
    setup: list
    commands: list
    least_instances: int


class Benchmark(NamedTuple):
    arguments: list
    measurements: list


class Result(NamedTuple):
    measurement: Measurement
    before: dict  # What perf_inspect told before the commands,
    answers: list  # what the commands answered,
    after: dict  # and what perf_inspect told after them.
    drawn: dict


def colonnade():
    """A camera, a sun and 16 x 16 pillars of the PBR test kit."""
    entities = [
        {
            "name": "BenchCamera",
            "components": {
                "Camera": {"is_active": True},
                "Projection": {"fov_y_deg": 60.0, "near_plane_m": 0.1, "far_plane_m": 1000.0},
                "Exposure": {"ev100": 14.5},
                "Transform": {"position": [0.0, 7.5, -22.0], "rotation": [-22.5, 180.0, 0.0]},
            },
        },
        {
            "name": "BenchSunAndSky",
            "components": {
                "Transform": {"rotation": [-51.4618, -123.1785, 0.0]},
                "DirectionalLight": {
                    "color": [1.0, 0.96, 0.89],
                    "illuminance_lux": 100000.0,
                    "shadow_cascade_count": 4,
                    "shadow_max_distance_m": 85.0,
                    "shadow_normal_bias_m": 0.025,
                },
                "Environment": {
                    "sky_zenith_color": [0.09, 0.26, 0.68],
                    "sky_horizon_color": [0.58, 0.75, 0.95],
                    "ground_color": [0.15, 0.14, 0.13],
                    "sky_luminance_nits": 27800.0,
                },
            },
        },
        {
            "name": "BenchFloor",
            "components": {
                "Mesh": {"mesh_asset_path": "engine://primitives/plane"},
                "MaterialOverride": {
                    "material_asset_path": "engine://materials/checker",
                    "tint_color": [0.82, 0.84, 0.86, 1.0],
                    "uv_scale": [24.0, 24.0],
                },
                "Transform": {"scale": [80.0, 1.0, 80.0]},
            },
        },
    ]
    for row in range(16):
        for column in range(16):
            place = [(column - 7.5) * 2.8, 0.0, (row - 7.5) * 2.8]
            entities.append(
                {
                    "name": f"Pillar_{column}_{row}",
                    "components": {
                        "Mesh": {"mesh_asset_path": "engine://models/pbr_test_kit/pbr_test_kit.gltf"},
                        "Transform": {"position": place},
                    },
                }
            )
    return {"schema_version": 5, "scene_name": "benchmark_colonnade", "entities": entities}


def drawn_frames(count):
    """A longer step draws only its last frames."""
    return [("sim_step", {"frames": 1})] * count


def scene_benchmark(scene, frames, least_instances):
    # tools/playtest/content holds the close-up of a character. Relative, as each side of a comparison has its own.
    arguments = ["--game-content-root", "tools/playtest/content", "--scene", scene]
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
    if "/" in name:
        game, _, scene = name.partition("/")
        measurement = Measurement(name, drawn_frames(WARMUP_FRAMES), drawn_frames(frames), 1)
        return [Benchmark(["--game", game, "--scene", f"game://scenes/{scene}.scene.json"], [measurement])]
    playtest = ("playtest_run", {"path": "game://playtests/escape.playtest.json"})
    checkpoint = ("world_send_request", {"type": "LoadGameRequest", "fields": {"slot": "checkpoint"}})
    measurements = [
        Measurement("showcase: escape playtest", drawn_frames(WARMUP_FRAMES), [playtest], 1),
        Measurement("showcase: escape checkpoint", [checkpoint, *drawn_frames(WARMUP_FRAMES)], drawn_frames(frames), 1),
    ]
    return [Benchmark(["--game", "showcase", "--scene", "game://scenes/escape.scene.json"], measurements)]


def with_samples(benchmark):
    """The same with a look at the numbers once in FRAMES_PER_SAMPLE frames."""
    measurements = []
    for measurement in benchmark.measurements:
        commands = []
        for number, command in enumerate(measurement.commands, 1):
            commands.append(command)
            if number % FRAMES_PER_SAMPLE == 0:
                commands.append(("perf_inspect", {}))
        measurements.append(measurement._replace(commands=commands))
    return benchmark._replace(measurements=measurements)


def requests_of(benchmark):
    """For each measurement its setup, the numbers before it, its commands, and the numbers after it. Then the card."""
    calls = []
    for measurement in benchmark.measurements:
        calls += [*measurement.setup, ("perf_reset", {}), ("perf_inspect", {})]
        calls += [*measurement.commands, ("perf_inspect", {}), ("engine_state", {"part": "render"})]
    calls.append(("engine_state", {"part": "rhi"}))
    return [
        {"jsonrpc": "2.0", "id": number, "method": method, "params": params}
        for number, (method, params) in enumerate(calls)
    ]


def results_of(benchmark, answers):
    results, place = [], 0
    for measurement in benchmark.measurements:
        before = place + len(measurement.setup) + 1
        after = before + len(measurement.commands) + 1
        between = answers[before + 1 : after]
        results.append(Result(measurement, answers[before], between, answers[after], answers[after + 1]))
        place = after + 2
    return results


def run(plana, benchmark, size, folder, checkout=REPO_ROOT):
    """The answers of the program, in the order of the requests."""
    requests = requests_of(benchmark)
    folder.mkdir(parents=True, exist_ok=True)
    request_file = folder / "requests.jsonl"
    request_file.write_text("".join(json.dumps(request) + "\n" for request in requests), encoding="utf-8")
    command = [str(plana), "--render", "--no-hot-reload", *benchmark.arguments]
    command += ["--width", str(size[0]), "--height", str(size[1])]
    done = subprocess.run(
        [*command, "--rpc-file", str(request_file)],
        cwd=checkout,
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
    measurement, before, _, after, drawn = result
    before_times, after_times = before["frame_wall_time_ms"], after["frame_wall_time_ms"]
    frames = after_times["timed_frames"] - before_times["timed_frames"]
    frame_ms = (after_times["total_ms"] - before_times["total_ms"]) / max(frames, 1)
    fps = 1000.0 / max(frame_ms, 1e-3)
    gpu_ms = after["gpu"].get("frame_time_ms")
    gpu = "no GPU time" if gpu_ms is None else f"GPU {gpu_ms:.2f} ms"
    line = (
        f"{measurement.name}: {frames} frames, {frame_ms:.2f} ms ({fps:.0f} FPS), "
        f"p99 {after_times['recent_p99_ms']:.2f} ms, {gpu}, tick {after['ticks']['avg_tick_ms']:.2f} ms, "
        f"{drawn['instances']} instances"
    )
    problems = []
    if drawn["instances"] < measurement.least_instances:
        problems.append(f"it drew {drawn['instances']} instances, not the {measurement.least_instances} it is about")
    if fps < least_fps:
        problems.append(f"{fps:.1f} FPS is below {least_fps:g}")
    if most_gpu_ms > 0 and gpu_ms is None:
        problems.append("the graphics card gives no times (--max-gpu-ms 0 goes without)")
    elif most_gpu_ms > 0 and gpu_ms > most_gpu_ms:
        problems.append(f"{gpu_ms:.2f} ms on the graphics card is above {most_gpu_ms:g}")
    return line, problems


def summarize(result):
    """{group: {name: number}} of one round."""
    after, memory = result.after, result.after["memory"]
    samples = [answer["gpu"] for answer in [*result.answers, after] if (answer.get("gpu") or {}).get("passes")]
    names = {drawn["name"] for sample in samples for drawn in sample["passes"]}
    passes = {name: [] for name in sorted(names)}
    for sample in samples:
        times = {drawn["name"]: drawn["duration_ms"] for drawn in sample["passes"]}
        for name, found in passes.items():
            found.append(times.get(name, 0.0))
    numbers = {
        "frame p50, ms": after["frame_wall_time_ms"]["recent_p50_ms"],
        "frame p95, ms": after["frame_wall_time_ms"]["recent_p95_ms"],
        "tick, ms": after["ticks"]["avg_tick_ms"],
        "GPU, ms": statistics.median(sample["frame_time_ms"] for sample in samples) if samples else None,
        "process memory, MB": memory.get("process_mb"),
        "GPU memory, MB": memory.get("gpu_used_mb"),
        "GPU memory reserved, MB": memory.get("gpu_reserved_mb"),
        # Less drawn is not faster.
        "instances": result.drawn["instances"],
        "triangles": result.drawn["triangles"],
    }
    return {
        "numbers": {name: number for name, number in numbers.items() if number is not None},
        "passes": {name: statistics.median(times) for name, times in passes.items()},
        "memory": {part["name"]: part["mb"] for part in memory.get("gpu_parts", [])},
    }


def middle(rounds, group, name):
    """(median, least, most) of the rounds of one side; what a round does not have, such as a pass, is 0."""
    found = [entry[group].get(name, 0.0) for entry in rounds]
    return statistics.median(found), min(found), max(found)


def describe_change(before_rounds, after_rounds):
    """Lines about the rounds of both sides, each a list of what `summarize` tells."""

    def line(group, name, digits):
        (before, *before_ends), (after, *after_ends) = (
            middle(rounds, group, name) for rounds in (before_rounds, after_rounds)
        )
        sides = [
            f"{value:.{digits}f} ({least:.{digits}f} to {most:.{digits}f})"
            for value, (least, most) in ((before, before_ends), (after, after_ends))
        ]
        if sides[0] == sides[1]:
            change = "same"
        elif before_ends[0] <= after_ends[1] and after_ends[0] <= before_ends[1]:
            change = "noise"
        else:
            change = f"{(after / before - 1) * 100:+.1f}%" if before else "new"
        return f"  {name}: {sides[0]} -> {sides[1]}  {change}"

    def names_of(rounds, group):
        return {name for entry in rounds for name in entry[group]}

    known = names_of(before_rounds, "numbers") & names_of(after_rounds, "numbers")
    lines = [line("numbers", name, 2) for name in after_rounds[0]["numbers"] if name in known]
    for group, title, digits in (("passes", "GPU passes, ms", 3), ("memory", "GPU memory, MB", 1)):
        sides = [names_of(rounds, group) for rounds in (before_rounds, after_rounds)]
        if not all(sides):  # A commit from before perf_inspect told them.
            continue
        change = {
            name: middle(after_rounds, group, name)[0] - middle(before_rounds, group, name)[0]
            for name in sides[0] | sides[1]
        }
        largest = sorted((name for name in change if change[name]), key=lambda name: (-abs(change[name]), name))
        lines.append(f"{title}, largest changes:" if largest else f"{title}: no change")
        lines += [line(group, name, digits) for name in largest[:LISTED_CHANGES]]
    return lines


def compare(sides, benchmark, size, folder):
    """Runs both in turns and prints the change. `sides` is [(checkout, program)], the one before first."""
    benchmark = with_samples(benchmark)
    rounds = [[], []]
    for number in range(ROUNDS):
        for side in (0, 1) if number % 2 == 0 else (1, 0):
            checkout, program = sides[side]
            # One side must not find what the other has saved.
            saves = ["--save-dir", str(folder / f"saves_{('before', 'after')[side]}")]
            own = benchmark._replace(arguments=[*benchmark.arguments, *saves])
            answers = run(program, own, size, folder, checkout)
            rounds[side].append([summarize(result) for result in results_of(benchmark, answers)])
    print(f"drawn with {answers[-1]['name']}")
    for place, measurement in enumerate(benchmark.measurements):
        before, after = ([entry[place] for entry in of_side] for of_side in rounds)
        title = f"{measurement.name}, median of {ROUNDS} rounds (least to most)"
        print(title, *describe_change(before, after), sep="\n", flush=True)


def git(*arguments):
    done = subprocess.run(["git", *arguments], cwd=REPO_ROOT, capture_output=True, encoding="utf-8")
    if done.returncode != 0:
        raise RuntimeError(f"git {arguments[0]}: {done.stderr.strip()}")
    return done.stdout.strip()


def build_before(commit):
    """(checkout, program) of the release build of that commit. The next comparison builds only what differs."""
    commit = git("rev-parse", "--verify", f"{commit}^{{commit}}")
    # Beside the main checkout, also when this one is a worktree.
    main = Path(git("rev-parse", "--path-format=absolute", "--git-common-dir")).parent
    checkout = main.parent / f"{main.name}.worktrees" / "benchmark_before"
    if checkout.exists():
        git("-C", str(checkout), "checkout", "--detach", commit)
    else:
        git("-c", "core.longpaths=true", "worktree", "add", "--detach", str(checkout), commit)
    print(f"building {commit[:10]} in {checkout}", flush=True)
    if subprocess.run(["cargo", "build", "--release", "--locked"], cwd=checkout, check=False).returncode != 0:
        raise RuntimeError(f"{commit[:10]} does not build")
    program, why_not = find_release_build(checkout)
    if program is None:
        raise RuntimeError(why_not)
    return checkout, program


def find_release_build(checkout=REPO_ROOT):
    program, why_not = find_built_program(profile="release", repo_root=str(checkout))
    if program is not None and profile_of(program) != "release":
        return None, "there is no release build: cargo build --release"
    return program, why_not


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    names = ["pbr", "toon", "escape"]
    known = f"{', '.join(names)} or <game>/<scene>"
    parser.add_argument("benchmarks", nargs="*", metavar="benchmark", help=f"{known} (default: {' '.join(names)})")
    parser.add_argument("--before", metavar="COMMIT", help="compare this checkout with that commit instead of judging")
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
    unknown = {name for name in args.benchmarks if name not in names and "/" not in name}
    if unknown:
        parser.error(f"no benchmark is called {', '.join(sorted(unknown))}; there are {known}")

    plana, why_not = (args.plana, None) if args.plana else find_release_build()
    if plana is None:
        print(f"benchmark: {why_not}", file=sys.stderr)
        return 2
    COLONNADE.parent.mkdir(parents=True, exist_ok=True)
    COLONNADE.write_text(json.dumps(colonnade()), encoding="utf-8")
    size, folder = (args.width, args.height), COLONNADE.parent
    try:
        sides = [build_before(args.before), (REPO_ROOT, plana)] if args.before else None
    except RuntimeError as error:
        print(f"benchmark: {error}", file=sys.stderr)
        return 2
    failed = 0
    for name in args.benchmarks or names:
        for benchmark in benchmarks_of(name, args.frames):
            try:
                if sides:
                    compare(sides, benchmark, size, folder)
                    continue
                answers = run(plana, benchmark, size, folder)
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
