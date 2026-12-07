#!/usr/bin/env python3
"""Writes the jump clips of the standard mannequin from key poses.

Jump is a jump from standing. JumpRun leaves the ground from one foot with the left knee leading, JumpRunMirror with
the right knee. Time 0 is the tick the character leaves the ground and the last frame is the pose it lands (or keeps
falling) with. The hips are placed so the feet reach the ground as the character does.

    python scripts/author_jump_clips.py
    python scripts/generate_mpfb2_human.py
"""

from __future__ import annotations

import argparse
import gzip
import json
import pathlib

from author_gait_clips import FPS, rotation, rotations, spline
from retarget_humanoid_clips import (
    HUMANOID_ORDER,
    HUMANOID_PARENT,
    STANDING_HIPS_NORMALIZED,
    Mannequin,
    q_conj,
    q_multiply,
    q_normalize,
    q_slerp,
)

# Each track is (time in seconds, value) keys; angles in degrees, forward, up and toes-down positive.
Track = list[tuple[float, float]]

# fmt: off
STANDING: dict[str, Track] = {
    "hips_up":     [(0.0, 0.05), (0.20, 0.02), (0.44, -0.02), (0.72, -0.02), (0.90, 0.02)],
    "lean":        [(0.0, 4.0), (0.22, 3.0), (0.46, 9.0), (0.90, 8.0)],
    "lead_thigh":  [(0.0, 2.0), (0.20, 14.0), (0.44, 46.0), (0.72, 34.0), (0.90, 20.0)],
    "lead_knee":   [(0.0, 8.0), (0.20, 34.0), (0.44, 72.0), (0.72, 44.0), (0.90, 22.0)],
    "lead_pitch":  [(0.0, 52.0), (0.20, 48.0), (0.44, 34.0), (0.72, 16.0), (0.90, 14.0)],
    "trail_thigh": [(0.0, -2.0), (0.20, 4.0), (0.44, 28.0), (0.72, 24.0), (0.90, 14.0)],
    "trail_knee":  [(0.0, 8.0), (0.20, 26.0), (0.44, 62.0), (0.72, 46.0), (0.90, 22.0)],
    "trail_pitch": [(0.0, 54.0), (0.20, 52.0), (0.44, 44.0), (0.72, 24.0), (0.90, 16.0)],
    "lead_arm":    [(0.0, 24.0), (0.18, 44.0), (0.44, 30.0), (0.72, 12.0), (0.90, 4.0)],
    "trail_arm":   [(0.0, 20.0), (0.18, 37.0), (0.44, 23.0), (0.72, 8.0), (0.90, 2.0)],
    "arm_out":     [(0.0, 14.0), (0.20, 27.0), (0.46, 46.0), (0.72, 46.0), (0.90, 30.0)],
    "elbow":       [(0.0, 32.0), (0.20, 44.0), (0.46, 38.0), (0.90, 30.0)],
}
RUNNING: dict[str, Track] = {
    "hips_up":     [(0.0, 0.05), (0.20, 0.03), (0.44, 0.00), (0.90, 0.00)],
    "lean":        [(0.0, 8.0), (0.30, 6.0), (0.60, 10.0), (0.90, 12.0)],
    "lead_thigh":  [(0.0, 52.0), (0.22, 66.0), (0.46, 58.0), (0.72, 40.0), (0.90, 27.0)],
    "lead_knee":   [(0.0, 82.0), (0.22, 78.0), (0.46, 52.0), (0.72, 26.0), (0.90, 22.0)],
    "lead_pitch":  [(0.0, 22.0), (0.22, 10.0), (0.46, 4.0), (0.72, 0.0), (0.90, 2.0)],
    "trail_thigh": [(0.0, -26.0), (0.22, -30.0), (0.46, -18.0), (0.72, 6.0), (0.90, 22.0)],
    "trail_knee":  [(0.0, 10.0), (0.22, 46.0), (0.46, 72.0), (0.72, 92.0), (0.90, 88.0)],
    "trail_pitch": [(0.0, 84.0), (0.22, 100.0), (0.46, 94.0), (0.72, 76.0), (0.90, 58.0)],
    "lead_arm":    [(0.0, -42.0), (0.24, -38.0), (0.50, -22.0), (0.90, -20.0)],
    "trail_arm":   [(0.0, 34.0), (0.24, 46.0), (0.50, 34.0), (0.90, 16.0)],
    "arm_out":     [(0.0, 18.0), (0.26, 28.0), (0.50, 36.0), (0.90, 26.0)],
    "elbow":       [(0.0, 84.0), (0.26, 66.0), (0.50, 56.0), (0.90, 72.0)],
}
# fmt: on
LENGTH_SEC = 0.9


def build_clip(name: str, tracks: dict[str, Track], lead: str, mannequin: Mannequin) -> dict:
    to_normalized = STANDING_HIPS_NORMALIZED / mannequin.pelvis_height_m
    frames = []
    for frame in range(round(LENGTH_SEC * FPS) + 1):
        value = {key: spline(track, 0.0, 0.0, min(frame / FPS, LENGTH_SEC)) for key, track in tracks.items()}
        pose = jump_pose(value, lead)
        hips = [0.0, (mannequin.pelvis_height_m + value["hips_up"]) * to_normalized, 0.0]
        frames.append(
            {
                "hips": [round(v, 5) for v in hips],
                "rotations": {bone: [round(c, 5) for c in pose[bone]] for bone in HUMANOID_ORDER},
            }
        )
    return {
        "name": name,
        "source": "PlanaEngine, scripts/author_jump_clips.py",
        "license": "CC0 1.0",
        "fps": FPS,
        "loop": False,
        "speed_mps": 0.0,
        "velocity_mps": [0.0, 0.0],
        "frames": frames,
    }


def jump_pose(value: dict[str, float], lead: str) -> dict:
    pelvis = rotation("x", 0.3 * value["lean"])
    chest = rotation("x", value["lean"])
    head = rotation("x", 0.2 * value["lean"])
    world = {
        "hips": pelvis,
        "spine": q_slerp(pelvis, chest, 0.4),
        "chest": q_slerp(pelvis, chest, 0.8),
        "upperChest": chest,
        "neck": q_slerp(chest, head, 0.5),
        "head": head,
    }
    for side, sign in (("left", 1.0), ("right", -1.0)):
        role = "lead" if side == lead else "trail"
        thigh, knee, pitch = (value[f"{role}_{part}"] for part in ("thigh", "knee", "pitch"))
        spread = rotation("z", 3.0 * sign)
        world[f"{side}UpperLeg"] = q_multiply(spread, rotation("x", -thigh))
        world[f"{side}LowerLeg"] = q_multiply(spread, rotation("x", knee - thigh))
        out = rotation("y", 5.0 * sign)
        world[f"{side}Foot"] = q_multiply(out, rotation("x", pitch))
        world[f"{side}Toes"] = q_multiply(out, rotation("x", pitch))
        world[f"{side}Shoulder"] = chest
        upper = rotations(("x", -value[f"{role}_arm"]), ("z", -sign * (90.0 - value["arm_out"])), ("x", 12.0))
        world[f"{side}UpperArm"] = q_normalize(q_multiply(chest, upper))
        world[f"{side}LowerArm"] = q_normalize(
            q_multiply(world[f"{side}UpperArm"], rotation("y", -sign * value["elbow"]))
        )
        world[f"{side}Hand"] = q_normalize(q_multiply(world[f"{side}LowerArm"], rotation("y", -sign * 6.0)))
    return {
        bone: q_normalize(q_multiply(q_conj(world[HUMANOID_PARENT[bone]]), world[bone]))
        if HUMANOID_PARENT[bone]
        else world[bone]
        for bone in HUMANOID_ORDER
    }


def build_clips(mannequin: Mannequin) -> list[dict]:
    return [
        build_clip("Jump", STANDING, "left", mannequin),
        build_clip("JumpRun", RUNNING, "left", mannequin),
        build_clip("JumpRunMirror", RUNNING, "right", mannequin),
    ]


def main() -> None:
    model_directory = pathlib.Path(__file__).resolve().parent.parent / "content" / "models" / "mpfb2_human"
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=pathlib.Path, default=model_directory / "clips")
    args = parser.parse_args()
    for clip in build_clips(Mannequin(model_directory / "mpfb2_human.glb")):
        text = json.dumps(clip, separators=(",", ":")) + "\n"
        (args.out / f"{clip['name']}.json.gz").write_bytes(gzip.compress(text.encode("utf-8"), mtime=0))
        print(f"[jump] {clip['name']}: {len(clip['frames'])} frames")


if __name__ == "__main__":
    main()
