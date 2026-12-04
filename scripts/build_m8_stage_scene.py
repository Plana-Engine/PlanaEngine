#!/usr/bin/env python3
"""Generates the M8 stage timeline showcase (m8_stage_timeline) and its procedural test media.

The M7 night stage (content/scenes/m7_stage_showcase.scene.json, scripts/build_m7_stage_scene.py) plus a Timeline
entity that plays, on the audio clock:
  - content/motions/m8_stage_camera.vmd: a procedural VMD with four camera shots (three hard cuts) and moon light
    color / direction keys. It is cooked at build time onto content/motions/m8_stage_rig.gltf, an empty MMD rig
    (camera and light keys need no bones), into the clip "motions/m8_stage_camera".
  - content/audio/m8_stage_tone.wav: a procedural test tone (120 BPM clicks, one chord per camera shot), read and
    decoded at runtime (8-bit mono 11025 Hz keeps it small in the repository).
Everything is CC0 / generated here. The heroine keeps her M7 idle; a dance needs an MMD model (Stage 1).

Usage: python scripts/build_m8_stage_scene.py
"""

import json
import math
import os
import struct
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from format_json import write_canonical  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CONTENT = os.path.join(ROOT, "content")

VMD_FPS = 30
MMD_UNIT_TO_METERS = 0.08
DURATION_SECONDS = 40
SHOT_SECONDS = 10
TONE_RATE = 11025

CAMERA_UUID = "00000000-0000-4000-8000-000000700001"
MOON_UUID = "00000000-0000-4000-8000-000000700002"
TIMELINE_UUID = "00000000-0000-4000-8000-000000800001"

# Engine-space camera keys: (time s, target m, (pitch, yaw, roll) rad, distance m, fov deg). The engine places the
# camera at target + Ry(yaw) Rx(pitch) Rz(roll) (0, 0, distance), looking at the target. A shot ends one VMD frame
# before the next one starts, which the cooker treats as a cut.
SHOTS = [
    # Wide, slow orbit across the stage.
    [(0.0, (0.0, 1.3, 0.0), (-0.1, -0.25, 0.0), 7.5, 38), (10.0, (0.0, 1.3, 0.0), (-0.1, 0.25, 0.0), 7.0, 34)],
    # Close upper body, drifting in.
    [(10.0, (0.0, 1.45, 0.0), (-0.03, 0.35, 0.0), 2.8, 30), (20.0, (0.0, 1.45, 0.0), (-0.03, 0.15, 0.0), 2.4, 30)],
    # Low side angle with a slight roll.
    [(20.0, (0.0, 1.2, 0.0), (0.12, -0.9, 0.04), 5.0, 40), (30.0, (0.0, 1.2, 0.0), (0.12, -0.6, 0.0), 4.6, 40)],
    # High crane pulling back over the truss light.
    [(30.0, (0.0, 1.0, -0.5), (-0.35, 0.0, 0.0), 8.0, 42), (40.0, (0.0, 1.0, -0.5), (-0.2, 0.0, 0.0), 10.0, 42)],
]
# Moon (DirectionalLight) keys: (time s, color, direction toward the sun).
LIGHT_KEYS = [
    (0.0, (0.5, 0.58, 0.85), (0.304, 0.862, 0.406)),
    (20.0, (0.85, 0.5, 0.75), (-0.35, 0.8, 0.45)),
    (40.0, (0.5, 0.58, 0.85), (0.304, 0.862, 0.406)),
]
# One chord per shot (Hz), so the cuts are audible.
CHORDS = [(220.0, 277.18, 329.63), (196.0, 246.94, 293.66), (174.61, 220.0, 261.63), (164.81, 207.65, 246.94)]
BPM = 120


def vmd_frame(seconds, end_of_shot):
    frame = int(round(seconds * VMD_FPS))
    return frame - 1 if end_of_shot else frame


def camera_key_bytes(frame, target, rotation, distance, fov):
    # Inverse of the cooker's mapping (tools/cooker/src/VmdCooker.cpp CameraValues): MMD units, mirrored Z,
    # pitch / yaw as they are and roll negated (VMD camera angles are the view's rotation), and distance negative in
    # front of the target.
    pos = (target[0] / MMD_UNIT_TO_METERS, target[1] / MMD_UNIT_TO_METERS, -target[2] / MMD_UNIT_TO_METERS)
    rot = (rotation[0], rotation[1], -rotation[2])
    # Equal bezier control bytes (x1 == y1, x2 == y2) are the linear curve in any byte order.
    interp = bytes([64] * 24)
    return (
        struct.pack("<If3f3f", frame, -distance / MMD_UNIT_TO_METERS, *pos, *rot) + interp + struct.pack("<IB", fov, 0)
    )


def light_key_bytes(frame, color, to_sun):
    # The cooker turns MMD's travel direction d into sun_direction (-dx, -dy, dz).
    travel = (-to_sun[0], -to_sun[1], to_sun[2])
    return struct.pack("<I3f3f", frame, *color, *travel)


def build_vmd():
    out = bytearray(b"Vocaloid Motion Data 0002".ljust(30, b"\0"))
    out += b"m8_stage".ljust(20, b"\0")
    out += struct.pack("<I", 0)  # Bone keys.
    out += struct.pack("<I", 0)  # Morph keys.
    cameras = []
    for shot_index, shot in enumerate(SHOTS):
        last_shot = shot_index == len(SHOTS) - 1
        for key_index, (time, target, rotation, distance, fov) in enumerate(shot):
            end_of_shot = key_index == len(shot) - 1 and not last_shot
            cameras.append(camera_key_bytes(vmd_frame(time, end_of_shot), target, rotation, distance, fov))
    out += struct.pack("<I", len(cameras)) + b"".join(cameras)
    out += struct.pack("<I", len(LIGHT_KEYS))
    for time, color, to_sun in LIGHT_KEYS:
        out += light_key_bytes(vmd_frame(time, False), color, to_sun)
    out += struct.pack("<I", 0)  # Self shadow keys.
    out += struct.pack("<I", 0)  # IK keys.
    return bytes(out)


def build_tone():
    samples = bytearray()
    beat = 60.0 / BPM
    for index in range(DURATION_SECONDS * TONE_RATE):
        t = index / TONE_RATE
        chord = CHORDS[min(int(t // SHOT_SECONDS), len(CHORDS) - 1)]
        pad = sum(math.sin(2.0 * math.pi * f * t) for f in chord) / len(chord)
        since_beat = t % beat
        # Short decaying click on each beat, louder on the bar.
        accent = 1.0 if int(round((t - since_beat) / beat)) % 4 == 0 else 0.6
        click = accent * math.exp(-since_beat * 40.0) * math.sin(2.0 * math.pi * 880.0 * since_beat)
        value = 0.25 * pad + 0.45 * click
        samples.append(max(0, min(255, int(round(128 + 127 * value)))))
    header = b"RIFF" + struct.pack("<I", 36 + len(samples)) + b"WAVE"
    header += b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, TONE_RATE, TONE_RATE, 1, 8)
    header += b"data" + struct.pack("<I", len(samples))
    return header + bytes(samples)


def build_scene():
    with open(os.path.join(CONTENT, "scenes", "m7_stage_showcase.scene.json"), encoding="utf-8") as handle:
        scene = json.load(handle)
    scene["scene_name"] = "m8_stage_timeline"
    camera = next(entity for entity in scene["entities"] if entity["uuid"] == CAMERA_UUID)
    # The timeline owns this camera; the free-fly camera (tag FreeCamera) would fight it.
    camera["name"] = "TimelineCamera"
    camera["tag"] = "Timeline"
    assert any(
        entity["uuid"] == MOON_UUID and "DirectionalLight" in entity["components"] for entity in scene["entities"]
    )
    scene["entities"].append(
        {
            "uuid": TIMELINE_UUID,
            "name": "StageTimeline",
            "tag": "Timeline",
            "components": {
                "Timeline": {
                    "clip_path": "motions/m8_stage_camera",
                    "camera_clip_path": "",
                    "audio_path": "engine://audio/m8_stage_tone.wav",
                    "audio_offset_sec": 0.0,
                    "camera": CAMERA_UUID,
                    "light": MOON_UUID,
                    "performer": "00000000-0000-0000-0000-000000000000",
                    "playing": True,
                },
            },
        }
    )
    return scene


def write_bytes(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as handle:
        handle.write(data)
    print(f"Wrote {os.path.relpath(path, ROOT)} ({len(data)} bytes)")


def main():
    write_bytes(os.path.join(CONTENT, "motions", "m8_stage_camera.vmd"), build_vmd())
    rig = {
        "asset": {"version": "2.0", "generator": "scripts/build_m8_stage_scene.py"},
        "extras": {"mmd": {"bones": [], "morphs": []}},
    }
    write_bytes(
        os.path.join(CONTENT, "motions", "m8_stage_rig.gltf"),
        (json.dumps(rig, indent=2, sort_keys=True) + "\n").encode("utf-8"),
    )
    write_bytes(os.path.join(CONTENT, "audio", "m8_stage_tone.wav"), build_tone())
    path = os.path.join(CONTENT, "scenes", "m8_stage_timeline.scene.json")
    write_canonical(path, build_scene())
    print(f"Wrote {os.path.relpath(path, ROOT)}")


if __name__ == "__main__":
    main()
