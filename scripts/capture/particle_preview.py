#!/usr/bin/env python3
"""Renders .particle.json effects into a short preview video and a still sheet, on a fixed stage and camera.

    python scripts/capture/particle_preview.py scratch/fx/fire_a.particle.json --name fire
    python scripts/capture/particle_preview.py engine://particles/showcase/campfire.particle.json --stage day
    python scripts/capture/particle_preview.py fire_a.particle.json fire_b.particle.json fire_c.particle.json --name
    fire_pick
    python scripts/capture/particle_preview.py fire_a.particle.json --reference reference/fire.mp4 --name fire_vs_ref
    python scripts/capture/particle_preview.py scratch/fx/fire_a.particle.json --window

Each effect plays at the world origin, pointing up, in one headless engine run on the deterministic clock
(`plana --write-movie`, fixed seed and frame rate), so the same file always gives the same frames.
Everything goes to scratch/particle_preview/<name>/:
- preview.mp4: the effects side by side, left to right in the order given, then the reference if there is one.
- sheet.jpg: 8 stills of that row in time order (left to right, then down), for an AI or a quick look on a phone.
- <effect>/: the engine's movie folder (frames, movie.json) for each effect.

With --window the one effect plays on the same stage in a window and keeps playing until the window is closed: saving
the file plays it again from the start, the same way, and agent tools (render_capture, sim_step, engine_state
particles) reach it like any engine in a window.
An effect file is played where it is, as game://<file> with its folder as the game content root; its textures must be
engine:// ones. An effect whose emitters only burst (no rate and no burst interval, or every emitter with a duration)
plays once: the clip loops until --seconds is filled, and in a window the effect plays again once its last particle has
died. --once / --looping overrides that guess.

From a request to a picked effect:
1. Copy the closest content/particles/showcase/*.particle.json to scratch/fx/ and edit it there. Drafts never go to
   content/. engine/particles/src/ParticleEffect.cpp holds every key and its range.
2. Preview it, look at sheet.jpg, change one or two things, preview again. If it does not fit the picture, change the
   camera (--distance, --target-height), not the effect.
3. Show the user 2 or 3 candidates that go in different directions, side by side, and let them pick.
4. Move the picked file to content/particles/ (of the game, if only that game uses it) and point the prefab at it.

Needs a built plana (build/<preset>/bin) and ffmpeg on PATH. Standard library only.
"""

import argparse
import json
import math
import os
import shutil
import subprocess
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from encode_movie import read_description  # noqa: E402
from lookdev_capture import default_exe  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
STAGES = ("night", "day")
SHEET_STILLS = 8
SHEET_WIDTH = 2048
ONCE_TAIL_SEC = 0.5


def read_effect(source):
    """Returns the parsed effect JSON of a file path or an engine:// path."""
    path = source
    if source.startswith("engine://"):
        path = os.path.join(ROOT, "content", source[len("engine://") :])
    with open(path, encoding="utf-8") as handle:
        return json.load(handle)


def max_value(value):
    """Largest number a module value can take: a constant or {"random": [min, max]}."""
    if isinstance(value, dict) and "random" in value:
        return max(value["random"])
    return float(value)


def plays_once(effect):
    """True when no emitter keeps emitting forever: every emitter only bursts or stops after its duration."""
    for emitter in effect.get("emitters", []):
        spawn = emitter.get("spawn", {})
        continuous = spawn.get("rate_per_sec", 0.0) > 0.0 or spawn.get("burst_interval_sec", 0.0) > 0.0
        if continuous and spawn.get("duration_sec", 0.0) <= 0.0:
            return False
    return True


def once_length_sec(effect):
    """Seconds from the start of a Once effect until its last particle dies."""
    length = 0.0
    for emitter in effect.get("emitters", []):
        lifetime = 1.0
        for module in emitter.get("init", []):
            if module.get("type") == "Lifetime":
                lifetime = max_value(module["sec"])
        length = max(length, emitter.get("spawn", {}).get("duration_sec", 0.0) + lifetime)
    return length + ONCE_TAIL_SEC


def camera_transform(distance_m, target_height_m, tilt_down_deg):
    """Camera on +Z looking back at the point target_height_m above the origin, tilted tilt_down_deg down."""
    tilt_down = math.radians(tilt_down_deg)
    position = [0.0, target_height_m + distance_m * math.sin(tilt_down), distance_m * math.cos(tilt_down)]
    return {"position": [round(value, 4) for value in position], "rotation": [-tilt_down_deg, 0.0, 0.0]}


def write_json(path, value):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        json.dump(value, handle, indent=2)
        handle.write("\n")


BACKDROP_ENTITY = {
    "name": "Backdrop",
    "components": {
        "MaterialOverride": {"material_asset_path": "engine://materials/checker", "uv_scale": [3.0, 2.0]},
        "Mesh": {"mesh_asset_path": "engine://primitives/plane"},
        "Transform": {"position": [0.0, 2.0, -1.5], "rotation": [90.0, 0.0, 0.0], "scale": [6.0, 1.0, 4.0]},
    },
}


def write_scene(path, stage, effect_path, once, camera, effect_height_m, backdrop=False, repeat=False):
    """Writes the preview scene: the stage's camera and stage prefabs plus one entity playing the effect.

    With backdrop, a checkered wall stands behind the effect, so screen distortion and thin smoke show.
    With repeat, a once effect plays again after its last particle dies instead of ending (the window).
    """
    effect_component = {"effect_path": effect_path}
    if once:
        effect_component["once"] = True
        if repeat:
            effect_component["repeat"] = True
    write_json(
        path,
        {
            "schema_version": 5,
            "scene_name": "particle_preview",
            "entities": [
                {
                    "name": "PreviewCamera",
                    "components": {
                        "Prefab": {"path": f"engine://prefabs/particle_preview/{stage}_camera.prefab.json"},
                        "Transform": camera,
                    },
                },
                {
                    "name": "Stage",
                    "components": {
                        "Prefab": {"path": f"engine://prefabs/particle_preview/{stage}_stage.prefab.json"},
                        "Transform": {},
                    },
                },
                {
                    "name": "Effect",
                    "components": {
                        "ParticleEffect": effect_component,
                        "Transform": {"position": [0.0, effect_height_m, 0.0], "rotation": [90.0, 0.0, 0.0]},
                    },
                },
                *([BACKDROP_ENTITY] if backdrop else []),
            ],
        },
    )


def effect_label(source, used):
    """Short unique folder name for an effect: its file name without .particle.json."""
    base = os.path.basename(source).removesuffix(".json").removesuffix(".particle")
    label = base
    suffix = 2
    while label in used:
        label = f"{base}_{suffix}"
        suffix += 1
    used.add(label)
    return label


def effect_content(source):
    """(effect path, game content root or None) the engine plays a file path or an engine:// path as: a file is played
    where it is, so saving it reaches a running engine."""
    if source.startswith("engine://"):
        return source, None
    return f"game://{os.path.basename(source)}", os.path.dirname(os.path.abspath(source))


def prepare_effect(args, source, label, output_directory, repeat=False):
    """Writes one effect's preview scene; returns (engine arguments that open it, effect JSON, once)."""
    effect = read_effect(source)
    once = plays_once(effect) if args.mode == "auto" else args.mode == "once"
    effect_path, game_content_root = effect_content(source)
    scene = os.path.join(output_directory, "scenes", f"{label}.scene.json")
    camera = camera_transform(args.distance, args.target_height, args.tilt_down)
    write_scene(scene, args.stage, effect_path, once, camera, args.effect_height, args.backdrop, repeat)
    command = ["--scene", scene]
    if game_content_root is not None:
        command += ["--game-content-root", game_content_root]
    return command + ["--width", str(args.width), "--height", str(args.height), "--seed", str(args.seed)], effect, once


def render_effect(args, exe, source, label, output_directory):
    """Runs the engine once for one effect; returns (movie folder, its movie.json, once)."""
    opening, effect, once = prepare_effect(args, source, label, output_directory)
    length_sec = min(once_length_sec(effect), args.seconds) if once else args.seconds
    frames = max(1, round(length_sec * args.fps))
    movie_directory = os.path.join(output_directory, label)
    if os.path.isdir(movie_directory):
        shutil.rmtree(movie_directory)
    command = [
        exe,
        *opening,
        "--write-movie",
        movie_directory,
        "--frames",
        str(frames),
        "--frame-rate",
        str(args.fps),
        "--no-hot-reload",
    ]
    print(f"[{label}] {'once' if once else 'looping'}, {frames} frames: {subprocess.list2cmdline(command)}")
    result = subprocess.run(command, check=False)
    if result.returncode != 0:
        raise RuntimeError(f"plana failed for {source} (exit {result.returncode})")
    return movie_directory, read_description(movie_directory), once


def build_preview_command(args, columns, reference, output):
    """ffmpeg command that repeats each column until --seconds is filled and puts them side by side, reference last."""
    total_frames = round(args.seconds * args.fps)
    command = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y"]
    filters = []
    for index, (movie_directory, description) in enumerate(columns):
        repeats = math.ceil(total_frames / description["frame_count"]) - 1
        pattern = os.path.join(movie_directory, description["frame_pattern"])
        command += ["-stream_loop", str(repeats), "-framerate", str(args.fps), "-i", pattern]
        filters.append(f"[{index}:v]null[c{index}]")
    if reference is not None:
        index = len(columns)
        if os.path.splitext(reference)[1].lower() in (".png", ".jpg", ".jpeg", ".webp"):
            command += ["-loop", "1", "-framerate", str(args.fps), "-i", reference]
        else:
            command += ["-stream_loop", "-1", "-i", reference]
        filters.append(f"[{index}:v]fps={args.fps},scale=-2:{args.height},setsar=1[c{index}]")
    count = len(filters)
    labels = "".join(f"[c{index}]" for index in range(count))
    filters.append(f"{labels}hstack=inputs={count}[v]" if count > 1 else f"{labels}null[v]")
    command += ["-filter_complex", ";".join(filters), "-map", "[v]", "-frames:v", str(total_frames), "-an"]
    command += ["-c:v", "libx264", "-pix_fmt", "yuv420p", "-crf", "20", output]
    return command


def build_sheet_command(args, preview, output, column_count):
    """ffmpeg command that takes SHEET_STILLS evenly spaced stills of the preview into a grid read left to right, top
    to bottom: 4 stills a row for one column of effects, 2 for two, 1 for more."""
    total_frames = round(args.seconds * args.fps)
    step = max(1, total_frames // SHEET_STILLS)
    picks = "+".join(f"eq(n\\,{index * step + step // 2})" for index in range(SHEET_STILLS))
    per_row = max(1, 4 // column_count)
    scale = f"scale=iw*min(1\\,{SHEET_WIDTH // per_row}/iw):-2"
    video = f"select='{picks}',{scale},tile={per_row}x{SHEET_STILLS // per_row}:padding=4:color=black"
    return [
        "ffmpeg",
        "-hide_banner",
        "-loglevel",
        "error",
        "-y",
        "-i",
        preview,
        "-vf",
        video,
        "-frames:v",
        "1",
        "-q:v",
        "3",
        output,
    ]


def play_in_window(args, exe):
    """Opens the one effect on the stage in a window; returns plana's exit code once the window is closed."""
    if len(args.effects) != 1 or args.reference is not None:
        print("particle_preview: --window plays one effect, without --reference", file=sys.stderr)
        return 1
    label = effect_label(args.effects[0], set())
    output_directory = os.path.join(ROOT, "scratch", "particle_preview", args.name or label)
    try:
        opening, _, _ = prepare_effect(args, args.effects[0], label, output_directory, repeat=True)
    except (OSError, ValueError) as error:
        print(f"particle_preview: {error}", file=sys.stderr)
        return 1
    command = [exe, "--window", *opening]
    print(subprocess.list2cmdline(command))
    return subprocess.run(command, check=False).returncode


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("effects", nargs="+", help=".particle.json files or engine:// paths (several: side by side)")
    parser.add_argument("--name", help="output folder under scratch/particle_preview (default: first effect's name)")
    parser.add_argument("--reference", help="reference video or image shown last, at the same height")
    parser.add_argument("--stage", choices=STAGES, default="night", help="night (dark, for glows) or day (smoke)")
    parser.add_argument("--seconds", type=float, default=15.0, help="video length (default 15)")
    parser.add_argument("--fps", type=int, default=30, help="frame rate (default 30)")
    parser.add_argument("--width", type=int, default=640, help="width of each effect's column (default 640)")
    parser.add_argument("--height", type=int, default=720, help="height (default 720)")
    parser.add_argument("--distance", type=float, default=5.0, help="camera distance in meters (default 5)")
    parser.add_argument("--target-height", type=float, default=1.2, help="height the camera looks at (default 1.2)")
    parser.add_argument("--tilt-down", type=float, default=8.0, help="camera tilt down in degrees (default 8)")
    parser.add_argument("--effect-height", type=float, default=0.0, help="height of the effect origin (default 0)")
    parser.add_argument("--backdrop", action="store_true", help="checkered wall behind the effect (distortion)")
    parser.add_argument("--seed", type=int, default=1, help="engine random seed (default 1)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--once", dest="mode", action="store_const", const="once", help="play once and loop the clip")
    mode.add_argument("--looping", dest="mode", action="store_const", const="looping", help="play continuously")
    parser.add_argument("--window", action="store_true", help="play one effect in a window until it is closed")
    parser.add_argument("--exe", default=None, help="plana executable (default: build/<preset>/bin/plana)")
    parser.set_defaults(mode="auto")
    args = parser.parse_args(argv)

    exe = args.exe or default_exe()
    if exe is None:
        print("particle_preview: no built plana found; build first or pass --exe", file=sys.stderr)
        return 1
    if args.window:
        return play_in_window(args, exe)
    if shutil.which("ffmpeg") is None:
        print("particle_preview: ffmpeg not found on PATH", file=sys.stderr)
        return 1
    if args.reference is not None and not os.path.isfile(args.reference):
        print(f"particle_preview: reference '{args.reference}' not found", file=sys.stderr)
        return 1
    used = set()
    labels = [effect_label(source, used) for source in args.effects]
    output_directory = os.path.join(ROOT, "scratch", "particle_preview", args.name or labels[0])
    os.makedirs(output_directory, exist_ok=True)

    columns = []
    for source, label in zip(args.effects, labels, strict=True):
        try:
            movie_directory, description, _ = render_effect(args, exe, source, label, output_directory)
        except (OSError, ValueError, RuntimeError) as error:
            print(f"particle_preview: {error}", file=sys.stderr)
            return 1
        columns.append((movie_directory, description))

    preview = os.path.join(output_directory, "preview.mp4")
    sheet = os.path.join(output_directory, "sheet.jpg")
    for command in (
        build_preview_command(args, columns, args.reference, preview),
        build_sheet_command(args, preview, sheet, len(columns) + (args.reference is not None)),
    ):
        if subprocess.run(command, check=False).returncode != 0:
            print(f"particle_preview: ffmpeg failed: {subprocess.list2cmdline(command)}", file=sys.stderr)
            return 1
    print(f"{preview}\n{sheet}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
