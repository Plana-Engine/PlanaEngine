#!/usr/bin/env python3
"""Runs a batch of locomotion variants of the Third Person Sample and builds the page to compare them.

    python scripts/motion_variants.py run scratch/variants/2026-12-09 --batch A     # measure, record, encode, page
    python scripts/motion_variants.py page scratch/variants/2026-12-09 --batch A    # page only, from earlier results

A batch folder holds up to 10 <id>.variant.json files (format: tests/support/MotionVariant.h). `run` measures each one
(TestMotionQuality.cpp, PLANA_MOTION_VARIANTS_DIR) into <folder>/results/<id>.metrics.json, records its review movie
(TestMotionReviewMovies.cpp) into <folder>/results/<id>.movie/ with its <id>.timeline.json, encodes it to MP4
(scripts/encode_movie.py) and then builds the page. Under each video, buttons play its worst foot slide, worst jerk and
largest body snap at half speed, and a graph of the timeline (foot heights, speed, clip switches, body snaps) follows
the video; tapping the graph seeks there. `page` writes <folder>/page/index.html with each variant's MP4 beside it: a
Korean, phone-sized page with one card per variant, labelled <batch><n> (A1, A2, ...) in file name order so a person can
name the ones that look natural, its tuning changes, the numbers that got worse or better than the batch's first
variant (or the --baseline metrics file) and the worst moment of each. Standard library only; `run` needs a
windows-debug (or other) build of plana_tests and ffmpeg on PATH. "Play all" at the top starts every video together
from the first one's time.
"""

import argparse
import html
import json
import os
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
VARIANT_SUFFIX = ".variant.json"
MAX_VARIANTS = 10
MEASURE_TEST = "*PLANA_MOTION_VARIANTS_DIR are measured"
MOVIE_TEST = "*review movies of the variants in PLANA_MOTION_VARIANTS_DIR"
TICK_SEC = 1.0 / 60.0
# Worst moments a button jumps to: (metric name ending, button text). The body snap comes from the timeline.
WORST_BUTTONS = (("foot_slide_max_step_cm", "최악 미끄러짐"), ("jerk_max_mps3", "최악 흔들림"))
# The button starts the video this long before the moment.
SEEK_LEAD_SEC = 0.5
# How far from the baseline a number may get before the page calls it worse or better, by unit suffix: (share of the
# baseline, fixed amount), wide enough to cover rounding and Windows/Linux floating point.
TOLERANCES = {"_cm": (0.1, 0.5), "_deg": (0.1, 3.0), "_sec": (0.1, 2.0 * TICK_SEC), "_mps3": (0.15, 5.0)}


def variant_ids(folder):
    """Returns the ids of the folder's variant files in file name order; raises ValueError when there are none or too
    many."""
    names = sorted(name for name in os.listdir(folder) if name.endswith(VARIANT_SUFFIX))
    if not names:
        raise ValueError(f"{folder} holds no *{VARIANT_SUFFIX} files")
    if len(names) > MAX_VARIANTS:
        raise ValueError(f"{folder} holds {len(names)} variants; a batch runs {MAX_VARIANTS} at most")
    return [name[: -len(VARIANT_SUFFIX)] for name in names]


def labels_for(ids, batch):
    """Maps each id to its label: the batch letter(s) and its 1-based place in ids."""
    return {variant_id: f"{batch}{index}" for index, variant_id in enumerate(ids, start=1)}


def tolerance(name):
    for suffix, allowed in TOLERANCES.items():
        if name.endswith(suffix):
            return allowed
    raise ValueError(f"motion metric {name} has no known unit suffix")


def compare(metrics, baseline):
    """Returns (worse, better, same) lists of (name, value, baseline value) for the numbers both hold; worse and
    better lie outside the tolerance, worse sorted by how far past it they are."""
    worse, better, same = [], [], []
    for name in sorted(metrics):
        if name not in baseline:
            continue
        value, base = metrics[name], baseline[name]
        share, fixed = tolerance(name)
        margin = abs(base) * share + fixed
        if value > base + margin:
            worse.append((name, value, base, (value - base) / margin))
        elif value < base - margin:
            better.append((name, value, base, (base - value) / margin))
        else:
            same.append((name, value, base, 0.0))
    worse.sort(key=lambda row: -row[3])
    better.sort(key=lambda row: -row[3])
    return worse, better, same


def describe_moment(moment):
    if not moment:
        return ""
    return f"{moment['time_sec']:.2f}초, 시작 +{moment['start_stand_ticks']}틱, {moment['animation']}"


def describe_changes(variant):
    """Short Korean lines for what the variant changes from the scene."""
    lines = []
    for component, fields in variant.get("player_components", {}).items():
        values = ", ".join(f"{key} = {value}" for key, value in fields.items())
        lines.append(f"{component}: {values}")
    for patch in variant.get("tuning_patches", []):
        fields = ", ".join(f"{key} = {value}" for key, value in patch["fields"].items())
        lines.append(f"{patch['domain']}: {fields}")
    if graph_patch := variant.get("graph_patch"):
        lines.append("graph: " + ", ".join(f"{key} = {value}" for key, value in graph_patch.items()))
    return lines or ["씬 그대로 (기준)"]


def metric_rows(rows, moments, css_class):
    out = []
    for name, value, base, _ in rows:
        moment = describe_moment(moments.get(name))
        out.append(
            f'<tr class="{css_class}"><td>{html.escape(name)}</td><td>{base:.3f}</td><td>{value:.3f}</td>'
            f"<td>{html.escape(moment)}</td></tr>"
        )
    return "".join(out)


def metric_table(rows, moments, css_class):
    if not rows:
        return "<p>없음</p>"
    return (
        "<table><tr><th>지표</th><th>기준</th><th>지금</th><th>최악의 순간</th></tr>"
        + metric_rows(rows, moments, css_class)
        + "</table>"
    )


def read_timeline(folder, variant_id):
    """Returns the review movie's timeline (TestMotionReviewMovies.cpp, MovieTimeline), or None when it was not
    recorded."""
    path = os.path.join(folder, "results", f"{variant_id}.timeline.json")
    if not os.path.isfile(path):
        return None
    with open(path, encoding="utf-8") as handle:
        return json.load(handle)


def worst_frames(timeline, moments):
    """Returns [(button text, movie frame)] for the variant's worst moments the movie shows: per WORST_BUTTONS the
    largest one among the scenarios of the movie's segments, then the frame with the largest body snap."""
    buttons = []
    if not timeline:
        return buttons
    first_frames = {}
    for segment in timeline["segments"]:
        for scenario in segment["scenarios"]:
            first_frames[scenario] = segment["first_frame"]
    for ending, text in WORST_BUTTONS:
        best = None
        for name, moment in moments.items():
            scenario, _, metric = name.partition(".")
            if metric != ending or scenario not in first_frames:
                continue
            if best is None or moment["value"] > best[0]:
                # Body 0 of a scenario is read before its first saved frame.
                best = (moment["value"], first_frames[scenario] + max(0, moment["tick"] - 1))
        if best is not None:
            buttons.append((text, best[1]))
    frames = timeline["frames"]
    if frames:
        snap = max(range(len(frames)), key=lambda index: frames[index]["body_pop_cm"])
        buttons.append((f"최대 튐 {frames[snap]['body_pop_cm']:.1f}cm", snap))
    return buttons


def timeline_block(label, timeline, moments):
    """The worst-moment buttons and the graph under a card's video (empty without a timeline)."""
    if not timeline:
        return ""
    frame_sec = timeline.get("frame_sec", TICK_SEC)
    buttons = "".join(
        f'<button data-seek="{max(0.0, frame * frame_sec - SEEK_LEAD_SEC):.3f}">{html.escape(text)}</button>'
        for text, frame in worst_frames(timeline, moments)
    )
    frames = timeline["frames"]
    data = {
        "frame_sec": frame_sec,
        "left": [frame["left_foot_cm"] for frame in frames],
        "right": [frame["right_foot_cm"] for frame in frames],
        "speed": [frame["speed_mps"] for frame in frames],
        "pop": [frame["body_pop_cm"] for frame in frames],
        "switches": [
            index for index in range(1, len(frames)) if frames[index]["animation"] != frames[index - 1]["animation"]
        ],
    }
    return (
        f'<div class="worst" data-video="{label}">{buttons}</div>'
        f'<canvas class="graph" data-video="{label}" height="120"></canvas>'
        f'<script type="application/json" id="timeline-{label}">{json.dumps(data, separators=(",", ":"))}</script>'
    )


def variant_card(label, variant_id, variant, result, baseline, timeline=None):
    title = html.escape(variant.get("title", variant_id))
    changes = "".join(f"<li>{html.escape(line)}</li>" for line in describe_changes(variant))
    if result is None:
        body = "<p>결과 없음: 측정이 끝나지 않았어요.</p>"
    else:
        moments = result.get("worst_moments", {})
        worse, better, same = compare(result["metrics"], baseline)
        body = (
            f'<p class="score"><span class="worse">나빠짐 {len(worse)}</span> · '
            f'<span class="better">좋아짐 {len(better)}</span> · 비슷 {len(same)}</p>'
            f"<h3>나빠진 지표</h3>{metric_table(worse, moments, 'worse')}"
            f"<h3>좋아진 지표</h3>{metric_table(better, moments, 'better')}"
            f"<details><summary>비슷한 지표 {len(same)}개</summary>{metric_table(same, moments, '')}</details>"
        )
    return (
        f'<section class="card" id="{label}"><h2><span class="label">{label}</span> {title}</h2>'
        f'<p class="id">{html.escape(variant_id)}</p>'
        f'<video id="video-{label}" controls muted playsinline preload="metadata" src="{label}.mp4"></video>'
        f"{timeline_block(label, timeline, (result or {}).get('worst_moments', {}))}"
        f"<ul>{changes}</ul>{body}</section>"
    )


PAGE_STYLE = """
body{font-family:system-ui,sans-serif;margin:0;padding:12px;background:#f6f6f4;color:#1d1d1b}
h1{font-size:1.25rem}.card{background:#fff;border-radius:12px;padding:12px;margin:0 0 16px;box-shadow:0 1px 3px #0002}
h2{font-size:1.1rem;margin:0 0 4px}h3{font-size:.95rem;margin:12px 0 4px}.label{background:#1d1d1b;color:#fff;
border-radius:6px;padding:2px 8px;margin-right:4px}.id{color:#777;font-size:.8rem;margin:0 0 8px}
video{width:100%;border-radius:8px;background:#000}table{width:100%;border-collapse:collapse;font-size:.75rem}
td,th{padding:3px 4px;border-bottom:1px solid #eee;text-align:left;word-break:break-word}
tr.worse td:nth-child(3),.worse{color:#b3261e;font-weight:600}tr.better td:nth-child(3),.better{color:#1b7f3b;
font-weight:600}.score{font-size:.95rem}.worst{display:flex;flex-wrap:wrap;gap:6px;margin:6px 0}
.worst button{border:0;border-radius:6px;padding:6px 10px;background:#1d1d1b;color:#fff;font-size:.8rem}
canvas.graph{width:100%;display:block;background:#fafafa;border-radius:6px}.legend{font-size:.75rem;color:#555}
"""

# Draws each card's timeline under its video with a cursor at the video's time; buttons seek and play at half speed.
PAGE_SCRIPT = """
const colors = {left: '#d0602a', right: '#2a6fd0', speed: '#1b7f3b'};
const graphHeight = 120;
for (const canvas of document.querySelectorAll('canvas.graph')) {
  const label = canvas.dataset.video;
  const video = document.getElementById('video-' + label);
  const data = JSON.parse(document.getElementById('timeline-' + label).textContent);
  const count = data.left.length;
  const draw = () => {
    const ratio = window.devicePixelRatio || 1;
    const width = canvas.clientWidth;
    canvas.width = width * ratio;
    canvas.height = graphHeight * ratio;
    const context = canvas.getContext('2d');
    context.scale(ratio, ratio);
    const x = index => index / Math.max(1, count - 1) * width;
    const vertical = (index, color) => {
      context.strokeStyle = color;
      context.beginPath();
      context.moveTo(x(index), 0);
      context.lineTo(x(index), graphHeight);
      context.stroke();
    };
    for (const index of data.switches) vertical(index, '#ccc');
    context.fillStyle = '#b3261e';
    data.pop.forEach((value, index) => {
      if (value > 3) {
        const bar = Math.min(graphHeight, value * 2);
        context.fillRect(x(index) - 1, graphHeight - bar, 2, bar);
      }
    });
    const line = (values, scale, color) => {
      context.strokeStyle = color;
      context.beginPath();
      values.forEach((value, index) => {
        const y = graphHeight - Math.min(graphHeight, value * scale);
        if (index) context.lineTo(x(index), y); else context.moveTo(x(index), y);
      });
      context.stroke();
    };
    line(data.left, 2, colors.left);
    line(data.right, 2, colors.right);
    line(data.speed, 15, colors.speed);
    vertical(Math.min(count - 1, video.currentTime / data.frame_sec), '#000');
  };
  video.addEventListener('timeupdate', draw);
  video.addEventListener('seeked', draw);
  window.addEventListener('resize', draw);
  const follow = () => {
    if (!video.paused) draw();
    requestAnimationFrame(follow);
  };
  requestAnimationFrame(follow);
  canvas.addEventListener('click', event => {
    const rect = canvas.getBoundingClientRect();
    video.currentTime = (event.clientX - rect.left) / rect.width * (count - 1) * data.frame_sec;
  });
  draw();
}
for (const button of document.querySelectorAll('.worst[data-video] button')) {
  button.addEventListener('click', () => {
    const video = document.getElementById('video-' + button.parentElement.dataset.video);
    video.currentTime = parseFloat(button.dataset.seek);
    video.playbackRate = 0.5;
    video.play();
  });
}
const playAll = document.getElementById('play-all');
if (playAll) {
  playAll.addEventListener('click', () => {
    const videos = [...document.querySelectorAll('video')];
    const start = videos.length ? videos[0].currentTime : 0;
    for (const video of videos) {
      video.currentTime = start;
      video.playbackRate = 1;
      video.play();
    }
  });
}
"""


def build_page(folder, batch, baseline_path=None):
    """Writes <folder>/page/index.html and copies each encoded <id>.mp4 next to it as <label>.mp4; returns the page
    path. The numbers are compared with baseline_path (a <id>.metrics.json), by default the first variant's result."""
    ids = variant_ids(folder)
    labels = labels_for(ids, batch)
    if baseline_path is None:
        baseline_path = os.path.join(folder, "results", f"{ids[0]}.metrics.json")
    baseline = {}
    if os.path.isfile(baseline_path):
        with open(baseline_path, encoding="utf-8") as handle:
            baseline = json.load(handle)["metrics"]
    page_directory = os.path.join(folder, "page")
    os.makedirs(page_directory, exist_ok=True)
    cards = []
    for variant_id in ids:
        with open(os.path.join(folder, variant_id + VARIANT_SUFFIX), encoding="utf-8") as handle:
            variant = json.load(handle)
        result_path = os.path.join(folder, "results", f"{variant_id}.metrics.json")
        result = None
        if os.path.isfile(result_path):
            with open(result_path, encoding="utf-8") as handle:
                result = json.load(handle)
        movie = os.path.join(folder, "results", f"{variant_id}.mp4")
        if os.path.isfile(movie):
            shutil.copyfile(movie, os.path.join(page_directory, f"{labels[variant_id]}.mp4"))
        cards.append(
            variant_card(labels[variant_id], variant_id, variant, result, baseline, read_timeline(folder, variant_id))
        )
    baseline_name = os.path.basename(baseline_path)
    page = (
        '<!DOCTYPE html><html lang="ko"><head><meta charset="utf-8">'
        '<meta name="viewport" content="width=device-width,initial-scale=1">'
        f"<title>로코모션 변형 {html.escape(batch)}</title><style>{PAGE_STYLE}</style></head><body>"
        f"<h1>로코모션 변형 {html.escape(batch)} ({len(ids)}개)</h1>"
        f"<p>기준: {html.escape(baseline_name)}. "
        f"자연스러워 보이는 변형을 이름표(예: {batch}1)로 알려 주세요. "
        "다음 변형은 고른 것에서 출발해요.</p>"
        '<p class="legend">그래프: <span style="color:#d0602a">왼발 높이</span> · '
        '<span style="color:#2a6fd0">오른발 높이</span> · <span style="color:#1b7f3b">속도</span> · '
        '<span style="color:#b3261e">몸 튐</span> · 회색 세로줄 = 클립 바뀜. '
        "그래프를 누르면 그 순간으로 가요.</p>"
        '<div class="worst"><button id="play-all">모두 같이 재생</button></div>'
        + "".join(cards)
        + f"<script>{PAGE_SCRIPT}</script></body></html>"
    )
    page_path = os.path.join(page_directory, "index.html")
    with open(page_path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(page)
    return page_path


def run_batch(folder, tests_exe, ffmpeg):
    """Measures and records every variant of the folder, then encodes the movies."""
    variant_ids(folder)
    results = os.path.join(folder, "results")
    os.makedirs(results, exist_ok=True)
    environment = dict(os.environ, PLANA_MOTION_VARIANTS_DIR=os.path.abspath(folder), PLANA_MOTION_RESULT_DIR=results)
    for test_name in (MEASURE_TEST, MOVIE_TEST):
        subprocess.run([tests_exe, test_name], env=environment, check=True)
    for variant_id in variant_ids(folder):
        movie = os.path.join(results, f"{variant_id}.movie")
        subprocess.run(
            [
                sys.executable,
                os.path.join(ROOT, "scripts", "encode_movie.py"),
                movie,
                "--ffmpeg",
                ffmpeg,
                "--output",
                os.path.join(results, f"{variant_id}.mp4"),
            ],
            check=True,
        )


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("run", "page"))
    parser.add_argument("folder", help="batch folder with up to 10 <id>.variant.json files")
    parser.add_argument("--batch", default="A", help="label prefix of this batch's variants (default A)")
    parser.add_argument(
        "--baseline",
        help="metrics file the page compares with (default: the first variant's results/<id>.metrics.json)",
    )
    parser.add_argument(
        "--tests",
        default=os.path.join(ROOT, "build", "windows-debug", "bin", "plana_tests.exe"),
        help="plana_tests executable for run",
    )
    parser.add_argument("--ffmpeg", default="ffmpeg", help="ffmpeg executable for run")
    args = parser.parse_args(argv)
    try:
        if args.command == "run":
            run_batch(args.folder, args.tests, args.ffmpeg)
        print(build_page(args.folder, args.batch, args.baseline))
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        print(f"motion_variants: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
