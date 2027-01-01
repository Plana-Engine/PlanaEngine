#!/usr/bin/env python3
"""Plays every sample game's AI playtests (samples/<game>/content/playtests/*.playtest.json) and leaves a report.

    python3 scripts/ci/playtests.py --output scratch/playtests [--runs 3]

For each scenario: runs `plana --game <game> --rpc playtest_run` headless (with `runs > 1` for back-to-back soak runs in
one process), saves its input as a replay (replay_save) and the report (including frame_budget and soak stability) as
<output>/<game>/<scenario>/report.json. With --video-sec, replays the last seconds of that input into a short 640x360
MP4 (--write-movie, then scripts/capture/encode_movie.py; needs ffmpeg), for passed and failed runs alike. Prints one
line per scenario, appends a Markdown table to --summary (CI: $GITHUB_STEP_SUMMARY) and exits 1 when any scenario did
not pass. The nightly CI run calls it; the runs need nothing but `cargo build`.
"""

import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "dev"))
from built_program import find_built_program  # noqa: E402

VIDEO_FRAME_RATE = 30
VIDEO_SIZE = (640, 360)


def find_scenarios(games_root: Path) -> list[tuple[str, str]]:
    """Returns (game, scenario name) for every samples/<game>/content/playtests/<name>.playtest.json, sorted."""
    found = []
    for path in sorted(games_root.glob("*/content/playtests/*.playtest.json")):
        found.append((path.parts[-4], path.name.removesuffix(".playtest.json")))
    return found


def part_of(scenarios: list, part: int, parts: int) -> list:
    """Every scenario is in exactly one of the parts, which are numbered from 1."""
    return scenarios[part - 1 :: parts]


def rpc(request_id: int, method: str, params: dict) -> str:
    return json.dumps({"jsonrpc": "2.0", "id": request_id, "method": method, "params": params})


def read_responses(stdout: str) -> dict[int, dict]:
    """Returns the JSON-RPC responses printed on stdout by id; lines that are not responses are skipped."""
    responses = {}
    for line in stdout.splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        try:
            response = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(response, dict) and "id" in response:
            responses[response["id"]] = response
    return responses


def report_from(responses: dict[int, dict], exit_code: int) -> dict:
    """Returns the playtest_run report, or a failed report that says why there is none or how the game failed later."""
    response = responses.get(1)
    if response is None:
        return {"passed": False, "failure": {"reason": "the game printed no playtest_run response (crash?)"}}
    if "error" in response:
        return {"passed": False, "failure": {"reason": response["error"].get("message", "playtest_run failed")}}
    report = response["result"]
    if exit_code != 0 and report["passed"]:
        reason = f"the game passed the playtest, then ended with exit code {exit_code} (log.txt)"
        return {**report, "passed": False, "failure": {"reason": reason}}
    return report


def row(game: str, scenario: str, report: dict, video: str, requested_runs: int = 1) -> dict:
    budget = report.get("frame_budget", {})
    frame_ms = report.get("performance", {}).get("frame_wall_time_ms", {})
    soak = report.get("soak", {})
    failure = report.get("failure", {})
    reason = failure.get("reason", "")
    if "Step" in failure:
        reason = f"step {failure['Step']}: {reason}"
    runs_passed = int(soak.get("runs_passed", 1 if report.get("passed", False) else 0))
    runs_total = int(soak.get("runs_requested", requested_runs))
    return {
        "game": game,
        "scenario": scenario,
        "passed": bool(report.get("passed", False)),
        "runs": f"{runs_passed}/{runs_total}",
        "sim_sec": round(float(report.get("sim_sec", 0.0)), 1),
        "wall_sec": round(float(report.get("wall_sec", 0.0)), 1),
        "avg_frame_ms": round(float(budget.get("average_frame_ms", frame_ms.get("avg_ms", 0.0))), 2),
        "p95_frame_ms": round(float(budget.get("p95_frame_ms", frame_ms.get("recent_p95_ms", 0.0))), 2),
        "max_frame_ms": round(float(budget.get("max_frame_ms", frame_ms.get("max_ms", 0.0))), 1),
        "long_frames": int(budget.get("long_frames", frame_ms.get("long_frames", 0))),
        "timed_frames": int(budget.get("timed_frames", frame_ms.get("timed_frames", 0))),
        "dropped_sim_sec": round(float(budget.get("dropped_sim_time_sec", 0.0)), 3),
        "reason": reason,
        "video": video,
    }


def line(entry: dict) -> str:
    verdict = "passed" if entry["passed"] else f"FAILED ({entry['reason']})"
    return (
        f"{entry['game']}/{entry['scenario']} (runs {entry['runs']}): {verdict}, "
        f"{entry['sim_sec']} s played in {entry['wall_sec']} s, "
        f"frame avg {entry['avg_frame_ms']} ms p95 {entry['p95_frame_ms']} ms max {entry['max_frame_ms']} ms "
        f"(long frames {entry['long_frames']}/{entry['timed_frames']})"
    )


def markdown(entries: list[dict]) -> str:
    header = (
        "| Game | Scenario | Runs | Result | Played (s) | Wall (s) | Frame avg / p95 / max (ms) | Long frames | Video |"
    )
    lines = [
        "### AI playtests & soak frame budget",
        "",
        header,
        "| --- | --- | --- | --- | --- | --- | --- | --- | --- |",
    ]
    for entry in entries:
        result = "✅ passed" if entry["passed"] else f"❌ {entry['reason']}"
        lines.append(
            f"| {entry['game']} | {entry['scenario']} | {entry['runs']} | {result} | {entry['sim_sec']} | "
            f"{entry['wall_sec']} | {entry['avg_frame_ms']} / {entry['p95_frame_ms']} / {entry['max_frame_ms']} | "
            f"{entry['long_frames']}/{entry['timed_frames']} | {entry['video'] or '-'} |"
        )
    return "\n".join(lines) + "\n\n"


def run_game(plana: Path, game: str, arguments: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(
        [str(plana), "--game", game, *arguments],
        cwd=REPO_ROOT,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        check=False,
        timeout=3600,
    )


def make_video(plana: Path, game: str, folder: Path, replay: str, duration_sec: float) -> str:
    """Replays the last seconds of the run into <folder>/video.mp4; returns its name, or "" when it failed."""
    frames = folder / "frames"
    movie = run_game(
        plana,
        game,
        [
            "--capture-dir",
            str(folder),
            "--write-movie",
            str(frames),
            "--frames",
            str(int(duration_sec * VIDEO_FRAME_RATE)),
            "--frame-rate",
            str(VIDEO_FRAME_RATE),
            "--width",
            str(VIDEO_SIZE[0]),
            "--height",
            str(VIDEO_SIZE[1]),
            "--rpc",
            rpc(1, "replay_play", {"path": replay, "watch_last_sec": duration_sec}),
        ],
    )
    if movie.returncode != 0:
        print(movie.stderr[-2000:], file=sys.stderr)
        shutil.rmtree(frames, ignore_errors=True)
        return ""
    encoded = subprocess.run(
        [
            sys.executable,
            "-B",
            str(REPO_ROOT / "scripts" / "capture" / "encode_movie.py"),
            str(frames),
            "--output",
            str(folder / "video.mp4"),
            "--crf",
            "23",
        ],
        check=False,
    )
    shutil.rmtree(frames, ignore_errors=True)
    return "video.mp4" if encoded.returncode == 0 else ""


def play(plana: Path, output: Path, game: str, scenario: str, runs: int, video_sec: float) -> dict:
    folder = output / game / scenario
    folder.mkdir(parents=True, exist_ok=True)
    replay = f"capture/{scenario}.replay.json"
    params: dict = {"path": f"game://playtests/{scenario}.playtest.json"}
    if runs > 1:
        params["runs"] = runs
    completed = run_game(
        plana,
        game,
        [
            "--capture-dir",
            str(folder),
            "--rpc",
            rpc(1, "playtest_run", params),
            "--rpc",
            rpc(2, "replay_save", {"path": replay}),
        ],
    )
    (folder / "log.txt").write_text(completed.stderr, encoding="utf-8")
    report = report_from(read_responses(completed.stdout), completed.returncode)
    (folder / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    video = ""
    if video_sec > 0 and (folder / f"{scenario}.replay.json").exists():
        video = make_video(plana, game, folder, replay, video_sec)
    return row(game, scenario, report, video, runs)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--plana", type=Path, help="the program to run (default: the newest that cargo built)")
    parser.add_argument("--output", type=Path, required=True, help="reports, replays and videos go here")
    parser.add_argument(
        "--runs",
        type=int,
        default=1,
        help="consecutive runs per scenario in one process for soak testing (default: 1)",
    )
    parser.add_argument("--video-sec", type=float, default=0.0, help="seconds of video per scenario (0: none)")
    parser.add_argument(
        "--part",
        type=int,
        nargs=2,
        default=(1, 1),
        metavar=("NUMBER", "PARTS"),
        help="play only this part of the scenarios, so that several machines share them",
    )
    parser.add_argument("--summary", type=Path, help="append the Markdown report here")
    args = parser.parse_args()
    if args.runs < 1:
        print("--runs must be at least 1", file=sys.stderr)
        return 2
    part, parts = args.part
    if not 1 <= part <= parts:
        print("--part needs a number from 1 to PARTS", file=sys.stderr)
        return 2

    plana, why_not = (args.plana, None) if args.plana else find_built_program()
    if plana is None:
        print(why_not, file=sys.stderr)
        return 1
    scenarios = find_scenarios(REPO_ROOT / "samples")
    if not scenarios:
        print("no samples/*/content/playtests/*.playtest.json found", file=sys.stderr)
        return 1
    entries = [
        play(Path(plana).resolve(), args.output.resolve(), game, name, args.runs, args.video_sec)
        for game, name in part_of(scenarios, part, parts)
    ]
    for entry in entries:
        print(line(entry))
    if args.summary:
        with args.summary.open("a", encoding="utf-8") as summary:
            summary.write(markdown(entries))
    (args.output / "summary.json").write_text(json.dumps(entries, indent=2) + "\n", encoding="utf-8")
    return 0 if all(entry["passed"] for entry in entries) else 1


if __name__ == "__main__":
    sys.exit(main())
