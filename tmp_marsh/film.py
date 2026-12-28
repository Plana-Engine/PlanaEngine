"""Temporary: films and pictures of the marsh for the pull request. python tmp_marsh/film.py <plana.exe> <out folder>"""

import json
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]


def walk(right, ahead, sec, run=False, look=(0, 0)):
    frame = {"MoveAxis": [right, ahead], "LookDelta": list(look)}
    if run:
        frame["Keys"] = ["LeftShift"]
    return [frame] * round(sec * 60)


def play(program, out, name, before, inputs, view=None, stills=()):
    requests = []

    def add(method, params):
        requests.append({"id": len(requests) + 1, "method": method, "params": params})

    for part in (before[i : i + 600] for i in range(0, len(before), 600)):
        add("sim_step", {"Frames": len(part), "Inputs": part})
    for i in range(0, len(inputs), 2):
        part = inputs[i : i + 2]
        add("sim_step", {"Frames": len(part), "Inputs": part})
        add("render_capture", {"Path": f"capture/f_{i // 2:05d}.png", **({"View": view} if view else {})})
    for still, still_view in stills:
        add("render_capture", {"Path": f"capture/{still}.png", "View": still_view})
    add("perf_inspect", {})
    folder = out / name
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    rpc = folder / "requests.rpc"
    rpc.write_text("\n".join(json.dumps(request) for request in requests), encoding="utf-8")
    command = [
        program,
        "--game",
        "showcase",
        "--render",
        "--no-hot-reload",
        "--width",
        "1280",
        "--height",
        "720",
        "--capture-dir",
        folder,
        "--scene",
        "game://scenes/marsh.scene.json",
        "--frames",
        "1",
        "--rpc-file",
        rpc,
    ]
    result = subprocess.run([str(part) for part in command], cwd=ROOT, capture_output=True, text=True, encoding="utf-8")
    (folder / "log.txt").write_text(result.stdout + result.stderr, encoding="utf-8")
    print(name, "exit", result.returncode, len(list(folder.glob("f_*.png"))), "frames")
    subprocess.run(
        [
            "ffmpeg",
            "-y",
            "-loglevel",
            "error",
            "-framerate",
            "30",
            "-i",
            str(folder / "f_%05d.png"),
            "-c:v",
            "libx264",
            "-pix_fmt",
            "yuv420p",
            "-crf",
            "21",
            str(out / f"{name}.mp4"),
        ],
        check=False,
    )
    for index, frame in enumerate(sorted(folder.glob("f_*.png"))):
        if index % 5 and "close" not in name and "wet" not in name:
            frame.unlink()
    for still, _ in stills:
        shutil.copy(folder / f"{still}.png", out / f"{name}_{still}.png")


def see(position, target):
    return {"Position": position, "LookAt": target}


program, out = sys.argv[1], pathlib.Path(sys.argv[2])
only = sys.argv[3:]
FILMS = {
    # The walk of a player: snow, mud, reeds and back.
    "walk": (
        walk(0, 0, 1),
        walk(-0.55, 0.85, 3.5)
        + walk(0.4, 1, 3.2, True)
        + walk(0, 1, 2.6, True)
        + walk(0.9, 0.5, 2.0)
        + walk(-0.3, -1, 3.0, True)
        + walk(0, 0, 1),
        None,
        [
            ("still_prints", see([0.2, 1.0, 9.6], [-0.8, 0.1, 7.9])),
            ("still_above", see([0.5, 5.0, -3.5], [0.2, 0.3, -8.0])),
        ],
    ),
    "snow_close": (walk(-0.55, 0.85, 2.0), walk(-0.3, 1, 1.6, True), see([-0.9, 1.0, 6.2], [-2.2, 0.4, 5.3]), []),
    "mud_close": (walk(0.05, 1, 3.4), walk(0, 1, 2.2, True), see([1.7, 0.55, -0.4], [0.1, -0.3, -1.6]), []),
    "mud_wet": (
        walk(0.05, 1, 3.4) + walk(0, 0, 200),
        walk(0, 1, 2.2, True),
        see([1.7, 0.55, -0.4], [0.1, -0.3, -1.6]),
        [],
    ),
    "reeds_close": (
        walk(0.02, 1, 6.0),
        walk(0, 1, 2.0, True) + walk(0, 0, 3.0),
        see([3.0, 2.6, -4.6], [0.0, 0.8, -8.0]),
        [],
    ),
}
for name, (before, inputs, view, stills) in FILMS.items():
    if not only or name in only:
        play(program, out, name, before, inputs, view, stills)
# The weather goes round: new snow, then the thaw.
if not only or "weather" in only:
    prints = walk(-0.55, 0.85, 3.5) + walk(0.4, 1, 3.0)
    for name, wait_sec in (("clear", 0), ("after_snow", 125), ("thaw", 200)):
        play(
            program,
            out,
            f"weather_{name}",
            prints + walk(0, 0, wait_sec),
            walk(0, 0, 0.2),
            None,
            [("prints", see([0.2, 1.0, 9.6], [-0.8, 0.1, 7.9])), ("mud", see([-0.6, 1.3, 3.6], [0.2, -0.3, 1.0]))],
        )
