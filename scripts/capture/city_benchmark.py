#!/usr/bin/env python3
"""The gate of large levels (docs/ROADMAP.md, "공통 성능 게이트 기준"): drives through a city of 4 km x 4 km at
250 km/h, in a window and in real time, and fails where a frame is late, memory grows or the same drive does not
end the same.

    cargo build --release
    python scripts/capture/city_benchmark.py               # 30 minutes, then the same drive again without a window
    python scripts/capture/city_benchmark.py --minutes 1   # while working on something

generated_city.py makes the city, the same from every seed; cooking it takes some minutes the first time. Leave the
window visible: nothing is drawn while it is minimized.

The numbers count only on the reference PC, whose screen has to be faster than 60 Hz.
"""

import argparse
import json
import statistics
import subprocess
import sys
import time
from pathlib import Path

import generated_city
from benchmark import REPO_ROOT, find_release_build

FOLDER = REPO_ROOT / "scratch" / "city"
CONTENT = FOLDER / "content"
MADE_FROM = FOLDER / "made_from.json"
LEAST_STILL_THINGS = 100_000
MOST_FRAME_MS = 1000 / 60
MOST_GPU_MS = 6.0
MOST_GPU_MEMORY_MB = 6 * 1024
# What the streets have at one end of the city and not at the other.
MOST_GROWTH = 1.05
SAMPLE_SEC = 2.0
# The first pictures compile shaders and load what stands around the start.
WARMUP_SEC = 10.0
REPLAY = "capture/city.replay.json"


class Engine:
    """A running plana that takes commands on its standard input."""

    def __init__(self, plana, arguments):
        command = [str(plana), "--mcp", "--no-hot-reload", "--game", "showcase"]
        command += ["--game-content-root", str(CONTENT), "--capture-dir", str(FOLDER / "captures")]
        command += ["--save-dir", str(FOLDER / "saves"), "--scene", "game://scenes/city.scene.json", *arguments]
        FOLDER.mkdir(parents=True, exist_ok=True)
        self.log = (FOLDER / "engine.log").open("w", encoding="utf-8")
        self.process = subprocess.Popen(
            command, cwd=REPO_ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.log, encoding="utf-8"
        )
        self.count = 0
        client = {"name": "city_benchmark", "version": "1"}
        self._ask("initialize", {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": client})
        self._send({"method": "notifications/initialized"})

    def _send(self, message):
        self.process.stdin.write(json.dumps({"jsonrpc": "2.0", **message}) + "\n")
        self.process.stdin.flush()

    def _ask(self, method, params):
        self.count += 1
        self._send({"id": self.count, "method": method, "params": params})
        for line in self.process.stdout:
            answer = json.loads(line) if line.startswith("{") else {}
            if answer.get("id") == self.count:
                if "error" in answer:
                    raise RuntimeError(f"{method}: {answer['error']['message']}")
                return answer["result"]
        raise RuntimeError(f"plana ended with code {self.process.wait()}: {self.log.name}")

    def call(self, name, **arguments):
        result = self._ask("tools/call", {"name": name, "arguments": arguments})
        text = next(part["text"] for part in result["content"] if part["type"] == "text")
        if result.get("isError"):
            raise RuntimeError(f"{name}: {text}")
        return json.loads(text)

    def quit(self):
        self.call("engine_quit")
        self.process.wait(60)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        if self.process.poll() is None:
            self.process.kill()
        self.log.close()


def prepare_city(plana, seed):
    """Makes and cooks it unless it is there already; returns how many still things it has."""
    source = Path(generated_city.__file__).read_text(encoding="utf-8")
    wanted = {"seed": seed, "source": source}
    known = json.loads(MADE_FROM.read_text(encoding="utf-8")) if MADE_FROM.exists() else {}
    if {key: known.get(key) for key in wanted} != wanted:
        print("making the city", flush=True)
        MADE_FROM.unlink(missing_ok=True)
        known = {**wanted, "still_things": generated_city.write_city(CONTENT, seed)}
    cooker = Path(plana).with_name("plana_cooker" + Path(plana).suffix)
    print("cooking the city", flush=True)
    with (FOLDER / "cook.log").open("w", encoding="utf-8") as log:
        # Compressed, as games ship them: other textures need four times the memory.
        command = [str(cooker), "--content", str(CONTENT), "--prefix", "game://", "--compress-textures"]
        subprocess.run(command, cwd=REPO_ROOT, stdout=log, stderr=log, check=True)
    MADE_FROM.write_text(json.dumps(known), encoding="utf-8")
    return known["still_things"]


def drive(plana, minutes, size):
    """(numbers of the start, a list of what perf_inspect told, the sum of the play)"""
    began = time.monotonic()
    with Engine(plana, ["--window", "--width", str(size[0]), "--height", str(size[1])]) as engine:
        while engine.call("perf_inspect", max_systems=1)["sim_ticks_executed"] == 0:
            time.sleep(0.05)
        start_sec = time.monotonic() - began
        time.sleep(WARMUP_SEC)
        engine.call("perf_reset")
        first, first_sec = engine.call("perf_inspect", max_systems=1), time.monotonic()
        samples = []
        while time.monotonic() - first_sec < minutes * 60:
            time.sleep(SAMPLE_SEC)
            samples.append(engine.call("perf_inspect", max_systems=8))
            engine.call("perf_reset")
        last, last_sec = engine.call("perf_inspect", max_systems=0), time.monotonic()
        drawn = engine.call("engine_state", part="render")
        replay = engine.call("replay_save", path=REPLAY)
        engine.quit()
    ticks = last["sim_ticks_executed"] - first["sim_ticks_executed"]
    frames = last["frame_wall_time_ms"]["timed_frames"] - first["frame_wall_time_ms"]["timed_frames"]
    whole = {
        "start_sec": start_sec,
        "frames": frames,
        "real_sec": last_sec - first_sec,
        "played_sec": ticks * last["ticks"]["tick_budget_ms"] / 1000,
        "drawn": drawn,
        "last": last,
        "replay": replay,
    }
    return samples, whole


def play_again(plana, replay):
    """Without a window every file is waited for where it is needed, as on a disk that is far too slow."""
    with Engine(plana, []) as engine:
        engine.call("replay_play", path=replay["path"], run_to_end=True)
        told = engine.call("replay_inspect")
        engine.quit()
    return told


def judge(still_things, samples, whole):
    """[(what, its number, whether it is good enough)]"""
    slowest = max(samples, key=lambda sample: sample["frame_wall_time_ms"]["max_ms"])
    slowest_ms = slowest["frame_wall_time_ms"]["max_ms"]
    late = sum(sample["frame_wall_time_ms"]["max_ms"] > MOST_FRAME_MS for sample in samples)
    gpu_ms = sorted(sample["gpu"].get("frame_time_ms") or 0.0 for sample in samples)
    gpu_mb = [sample["memory"].get("gpu_used_mb", 0.0) for sample in samples]
    process_mb = [sample["memory"]["process_mb"] for sample in samples]
    third = max(len(samples) // 3, 1)
    held_sec = whole["real_sec"] - whole["played_sec"]
    high_gpu_ms = gpu_ms[int(0.99 * (len(gpu_ms) - 1))]

    def growth(values):
        before, after = max(values[:third]), max(values[-third:])
        return f"{before:.0f} MB in the first third, {after:.0f} MB in the last", after <= before * MOST_GROWTH

    fps = whole["frames"] / whole["real_sec"]
    return [
        ("still things", f"{still_things}", still_things >= LEAST_STILL_THINGS),
        ("slowest frame", f"{slowest_ms:.2f} ms", slowest_ms <= MOST_FRAME_MS),
        ("samples with a late frame", f"{late} of {len(samples)} ({fps:.0f} FPS on average)", late == 0),
        ("time that the game stood still", f"{held_sec:.2f} s of {whole['real_sec']:.0f} s", held_sec < 0.1),
        (
            "graphics card, p99",
            f"{high_gpu_ms:.2f} ms (median {statistics.median(gpu_ms):.2f})",
            0 < high_gpu_ms <= MOST_GPU_MS,
        ),
        ("graphics memory", f"{max(gpu_mb):.0f} MB at most", 0 < max(gpu_mb) <= MOST_GPU_MEMORY_MB),
        ("graphics memory over time", *growth(gpu_mb)),
        ("process memory over time", *growth(process_mb)),
    ]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--plana", type=Path, help="the program to run (default: the release build)")
    parser.add_argument("--minutes", type=float, default=30.0, help="how long it drives (default 30, the most)")
    parser.add_argument("--seed", type=int, default=1, help="of the city (default 1)")
    parser.add_argument("--width", type=int, default=1920)
    parser.add_argument("--height", type=int, default=1080)
    args = parser.parse_args(argv)
    plana, why_not = (args.plana, None) if args.plana else find_release_build()
    if plana is None:
        print(f"city_benchmark: {why_not}", file=sys.stderr)
        return 2
    still_things = prepare_city(plana, args.seed)
    print(f"driving for {args.minutes:g} min", flush=True)
    samples, whole = drive(plana, args.minutes, (args.width, args.height))
    report = FOLDER / "report.json"
    report.write_text(json.dumps({"samples": samples, "whole": whole}), encoding="utf-8")
    verdicts = judge(still_things, samples, whole)
    print(f"playing {whole['replay']['tick_count']} ticks again", flush=True)
    told = play_again(plana, whole["replay"])
    end = told["result"]
    verdicts.append(("the same drive again", json.dumps(end)[:400], end["matches"]))
    print(f"the first tick was {whole['start_sec']:.1f} s after the start of the program")
    for what, number, is_good in verdicts:
        print(f"{'PASS' if is_good else 'FAIL'} {what}: {number}")
    print(f"all numbers: {report}")
    return 0 if all(is_good for *_, is_good in verdicts) else 1


if __name__ == "__main__":
    sys.exit(main())
