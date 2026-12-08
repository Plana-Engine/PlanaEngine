#!/usr/bin/env python3
"""Generates the test-only stage timeline scene (tests/scenes/stage_timeline) and its procedural test media.

A procedural night stage (CC0: only engine primitives) with the VRoid sample heroine at center stage, lit by
more than 100 local lights: a truss of colored spot lights (the front ones cast shadows, all of them scatter
in the froxel haze), a row of footlights and two rows of bulb point lights. The heroine gets the Toon key light
from one front spot. Volumetric haze uses the "stage_show" environment profile (froxels plus analytic beams) and
the post-process profile "stage_show" adds Bloom + DoF.

A Timeline entity plays, on the audio clock:
  - content/motions/stage_timeline_camera.vmd: a procedural VMD with four camera shots (three hard cuts) and moon light
    color / direction keys. It is cooked at build time onto content/motions/stage_timeline_rig.gltf, an empty MMD rig
    (camera and light keys need no bones), into the clip "engine://motions/stage_timeline_camera".
  - content/audio/stage_timeline_tone.wav: a procedural test tone (120 BPM clicks, one chord per camera shot), read and
    decoded at runtime (8-bit mono 11025 Hz keeps it small in the repository).
Everything is CC0 / generated here. The heroine keeps her idle; a dance needs an MMD model.

Usage: python scripts/generate_stage_timeline_scene.py
"""

import json
import math
import os
import struct
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from generate_character_closeup_scene import look_at_quat, primitive, transform  # noqa: E402
from sample_scene_parts import ZERO_UUID, normalize, stable_uuid, write_scene  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CONTENT = os.path.join(ROOT, "content")

VMD_FPS = 30
MMD_UNIT_TO_METERS = 0.08
DURATION_SEC = 40
SHOT_SEC = 10
TONE_RATE = 11025

CAMERA_UUID = "00000000-0000-4000-8000-000000700001"
MOON_UUID = "00000000-0000-4000-8000-000000700002"
TIMELINE_UUID = "00000000-0000-4000-8000-000000800001"

# Engine-space camera keys: (time s, target m, (pitch, yaw, roll) rad, distance m, fov deg). The engine places the
# camera at target + Ry(yaw) Rx(pitch) Rz(roll) (0, 0, -distance), looking at the target. A shot ends one VMD frame
# before the next one starts, which the cooker treats as a cut.
SHOTS = [
    # Wide, slow orbit across the stage.
    [(0.0, (0.0, 1.3, 0.0), (0.1, -0.25, 0.0), 7.5, 38), (10.0, (0.0, 1.3, 0.0), (0.1, 0.25, 0.0), 7.0, 34)],
    # Close upper body, drifting in.
    [(10.0, (0.0, 1.45, 0.0), (0.03, 0.35, 0.0), 2.8, 30), (20.0, (0.0, 1.45, 0.0), (0.03, 0.15, 0.0), 2.4, 30)],
    # Low side angle with a slight roll.
    [(20.0, (0.0, 1.2, 0.0), (-0.12, -0.9, -0.04), 5.0, 40), (30.0, (0.0, 1.2, 0.0), (-0.12, -0.6, 0.0), 4.6, 40)],
    # High crane pulling back over the truss light.
    [(30.0, (0.0, 1.0, 0.5), (0.35, 0.0, 0.0), 8.0, 42), (40.0, (0.0, 1.0, 0.5), (0.2, 0.0, 0.0), 10.0, 42)],
]
# Moon (DirectionalLight) keys: (time s, color, direction toward the sun).
LIGHT_KEYS = [
    (0.0, (0.5, 0.58, 0.85), (-0.304, 0.862, -0.406)),
    (20.0, (0.85, 0.5, 0.75), (0.35, 0.8, -0.45)),
    (40.0, (0.5, 0.58, 0.85), (-0.304, 0.862, -0.406)),
]
# One chord per shot (Hz), so the cuts are audible.
CHORDS = [(220.0, 277.18, 329.63), (196.0, 246.94, 293.66), (174.61, 220.0, 261.63), (164.81, 207.65, 246.94)]
BPM = 120


# Saturated stage gel colors, cycled over the truss.
GELS = [
    [1.0, 0.25, 0.55],
    [0.25, 0.55, 1.0],
    [0.65, 0.3, 1.0],
    [1.0, 0.75, 0.3],
    [0.3, 1.0, 0.8],
    [1.0, 1.0, 1.0],
]


def uuid(index):
    return stable_uuid(0x700000, index)


class SceneBuilder:
    def __init__(self):
        self.entities = []

    def add(self, name, tag, components):
        self.entities.append({"uuid": uuid(len(self.entities) + 1), "name": name, "tag": tag, "components": components})
        return self.entities[-1]["uuid"]

    def box(self, name, position, scale, tint):
        self.add(
            name,
            "Stage",
            {
                "StaticMesh": primitive("box", tint),
                "Transform": transform(position, scale=scale),
            },
        )

    def spot(
        self,
        name,
        position,
        target,
        color,
        intensity_lm,
        range_m,
        outer_deg,
        inner_deg,
        cast_shadows=False,
        volumetric_scale=1.0,
        toon_key_light=False,
    ):
        self.add(
            name,
            "Lighting",
            {
                "SpotLight": {
                    "cast_shadows": cast_shadows,
                    "color": color,
                    "enabled": True,
                    "inner_cone_deg": inner_deg,
                    "intensity_lm": intensity_lm,
                    "outer_cone_deg": outer_deg,
                    "range_m": range_m,
                    "toon_key_light": toon_key_light,
                    "volumetric_scale": volumetric_scale,
                },
                "Transform": transform(position, look_at_quat(position, target)),
            },
        )

    def point(self, name, position, color, intensity_lm, range_m, volumetric_scale=0.3):
        self.add(
            name,
            "Lighting",
            {
                "PointLight": {
                    "cast_shadows": False,
                    "color": color,
                    "enabled": True,
                    "intensity_lm": intensity_lm,
                    "range_m": range_m,
                    "volumetric_scale": volumetric_scale,
                },
                "Transform": transform(position),
            },
        )


def build_stage_entities():
    """The night stage: heroine, deck, LED wall, truss and 100+ local lights."""
    scene = SceneBuilder()
    heroine_uuid = uuid(4)
    camera_eye = [-1.6, 1.75, -6.8]
    camera_target = [0.0, 1.45, 0.0]
    scene.add(
        "StageCamera",
        "",
        {
            "Camera": {"is_active": True},
            "Projection": {"far_plane_m": 300.0, "fov_y_deg": 38.0, "near_plane_m": 0.05},
            "FreeFlyCamera": {"enabled": True},
            # Night stage exposure (physical light units, ARCHITECTURE 3.3).
            "Exposure": {"ev100": 5.0},
            "DepthOfField": {
                "focus_mode": "TrackTarget",
                "focus_target": heroine_uuid,
                "focus_distance_m": 6.8,
                "aperture_f_stop": 2.8,
                "sensor_height_mm": 24.0,
                "focus_smoothing_per_sec": 0.0,
            },
            "Transform": transform(camera_eye, look_at_quat(camera_eye, camera_target)),
        },
    )
    scene.add(
        "NightSky",
        "Environment",
        {
            "DirectionalLight": {
                "color": [0.5, 0.58, 0.85],
                "illuminance_lux": 1.54,
                "shadow_cascade_count": 2,
                "shadow_map_resolution": 1024,
                "shadow_max_distance": 30.0,
                "shadow_normal_bias": 0.02,
                "sun_direction": normalize([-0.3, 0.85, -0.4]),
            },
            "Environment": {
                "fog_profile": "stage_show",
                "ground_color": [0.02, 0.02, 0.025],
                "sky_luminance_nits": 3.07,
                "post_process_profile": "stage_show",
                "sky_horizon_color": [0.03, 0.035, 0.06],
                "sky_zenith_color": [0.005, 0.008, 0.02],
                "toon_profile": "default",
            },
        },
    )
    scene.add(
        "Ground",
        "Environment",
        {
            "StaticMesh": primitive("plane", [0.18, 0.18, 0.2, 1.0], (30.0, 30.0), True),
            "Transform": transform([0.0, 0.0, 0.0], scale=[60.0, 1.0, 60.0]),
        },
    )
    assert (
        scene.add(
            "VrmHeroine",
            "",
            {
                "Animator": {
                    "animation_graph_profile": "default",
                    "clip_asset_path": "engine://models/mpfb2_human/anim_Idle",
                    "start_time_sec": 0.0,
                    "enable_root_motion": False,
                    "looping": True,
                    "mode": "SingleClip",
                    "playback_speed": 1.0,
                    "playing": True,
                },
                "Expression": {"auto_blink_enabled": False, "blink": 0.0, "happy": 0.4, "relaxed": 0.1},
                "SkeletalMesh": {
                    "avatar_asset_path": "engine://models/vroid_sample_a/avatar",
                    "cast_shadows": True,
                    "master_pose": ZERO_UUID,
                    "material_override_path": "",
                    "mesh_asset_path": "engine://models/vroid_sample_a",
                    "skeleton_asset_path": "engine://models/vroid_sample_a/skeleton",
                    "tint_color": [1.0, 1.0, 1.0, 1.0],
                    "uv_scale": [1.0, 1.0],
                    "visible": True,
                },
                "SpringBone": {
                    "enabled": True,
                    "wind_scale": 1.0,
                    "stiffness_scale": 1.0,
                    "gravity_scale": 1.0,
                    "drag_scale": 1.0,
                },
                "Transform": transform([0.0, 0.5, 0.0]),
            },
        )
        == heroine_uuid
    )

    # Stage deck, back wall with LED-style panels, side towers and the overhead truss.
    scene.box("StageDeck", [0.0, 0.25, 0.5], [12.0, 0.5, 6.0], [0.12, 0.12, 0.14, 1.0])
    scene.box("BackWall", [0.0, 3.0, 3.6], [12.0, 6.0, 0.2], [0.05, 0.05, 0.07, 1.0])
    for index in range(5):
        x = 4.8 - index * 2.4
        scene.box(f"LedPanel{index}", [x, 3.2, 3.45], [2.0, 2.4, 0.06], GELS[index % len(GELS)] + [1.0])
    for side in (1.0, -1.0):
        scene.box(f"Tower{'L' if side > 0 else 'R'}", [side * 6.3, 3.0, 0.0], [0.4, 6.0, 0.4], [0.2, 0.2, 0.22, 1.0])
    scene.box("TrussFront", [0.0, 5.8, -1.4], [12.6, 0.3, 0.3], [0.2, 0.2, 0.22, 1.0])
    scene.box("TrussBack", [0.0, 5.8, 2.2], [12.6, 0.3, 0.3], [0.2, 0.2, 0.22, 1.0])

    # Key light for the Toon face shadow: a warm front spot aimed at the heroine.
    scene.spot(
        "KeySpot",
        [-1.2, 5.6, -4.0],
        [0.0, 1.5, 0.0],
        [1.0, 0.92, 0.85],
        77200.0,
        14.0,
        14.0,
        9.0,
        cast_shadows=True,
        volumetric_scale=1.0,
        toon_key_light=True,
    )

    # Front truss: 15 spots sweeping the stage floor (the outer ones cast shadows).
    for index in range(15):
        x = 5.6 - index * 0.8
        target = [x * 0.35 - 0.6 * math.sin(index * 1.7), 0.5, 0.5 - 0.8 * math.cos(index * 1.3)]
        scene.spot(
            f"FrontSpot{index:02d}",
            [x, 5.6, -1.4],
            target,
            GELS[index % len(GELS)],
            33800.0,
            9.0,
            11.0,
            7.0,
            cast_shadows=index in (0, 3, 7, 11, 14),
            volumetric_scale=1.0,
        )
    # Back truss: 15 spots fanned toward the audience (back-light beams through the haze).
    for index in range(15):
        x = 5.6 - index * 0.8
        target = [x * 1.4, 0.0, -6.0 - 1.5 * math.sin(index * 0.9)]
        scene.spot(
            f"BackSpot{index:02d}",
            [x, 5.6, 2.2],
            target,
            GELS[(index + 2) % len(GELS)],
            29000.0,
            12.0,
            9.0,
            5.0,
            volumetric_scale=1.2,
        )
    # Floor wash spots on the side towers.
    for index in range(10):
        side = 1.0 if index < 5 else -1.0
        y = 1.2 + (index % 5) * 1.0
        target = [-side * 2.0, 0.5, 0.5 - (index % 5) * 0.4 + 0.8]
        scene.spot(
            f"TowerSpot{index:02d}",
            [side * 6.0, y, -0.4],
            target,
            GELS[(index + 4) % len(GELS)],
            19300.0,
            10.0,
            16.0,
            10.0,
            volumetric_scale=0.6,
        )
    # Footlights along the stage lip.
    for index in range(24):
        x = 5.75 - index * 0.5
        scene.point(f"Footlight{index:02d}", [x, 0.6, -2.35], GELS[index % len(GELS)], 1210.0, 2.0)
    # Two rows of bulb lights on the back wall frame.
    for row in range(2):
        for index in range(20):
            x = 5.7 - index * 0.6
            scene.point(f"Bulb{row}_{index:02d}", [x, 1.0 + row * 4.6, 3.35], [1.0, 0.85, 0.6], 724.0, 1.6)
    return scene.entities


def vmd_frame(time_sec, end_of_shot):
    frame = int(round(time_sec * VMD_FPS))
    return frame - 1 if end_of_shot else frame


def camera_key_bytes(frame, target, rotation, distance, fov):
    # Inverse of the cooker's mapping (tools/cooker/include/plana/cooker/SourceConventions.h MmdCameraToEngine): MMD
    # units, mirrored X, yaw / roll as they are and pitch negated (VMD camera angles are the view's rotation), and
    # distance negative in front of the target.
    position = (-target[0] / MMD_UNIT_TO_METERS, target[1] / MMD_UNIT_TO_METERS, target[2] / MMD_UNIT_TO_METERS)
    rotation = (-rotation[0], rotation[1], rotation[2])
    position, rotation = (tuple(value + 0.0 for value in vector) for vector in (position, rotation))  # No -0.0.
    # Equal bezier control bytes (x1 == y1, x2 == y2) are the linear curve in any byte order.
    interp = bytes([64] * 24)
    return (
        struct.pack("<If3f3f", frame, -distance / MMD_UNIT_TO_METERS, *position, *rotation)
        + interp
        + struct.pack("<IB", fov, 0)
    )


def light_key_bytes(frame, color, to_sun):
    # The cooker turns MMD's travel direction d into sun_direction (dx, -dy, -dz).
    travel = tuple(value + 0.0 for value in (to_sun[0], -to_sun[1], -to_sun[2]))  # No -0.0.
    return struct.pack("<I3f3f", frame, *color, *travel)


def build_vmd():
    out = bytearray(b"Vocaloid Motion Data 0002".ljust(30, b"\0"))
    out += b"stage_timeline".ljust(20, b"\0")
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
    for index in range(DURATION_SEC * TONE_RATE):
        t = index / TONE_RATE
        chord = CHORDS[min(int(t // SHOT_SEC), len(CHORDS) - 1)]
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
    scene = {"schema_version": 5, "scene_name": "stage_timeline", "entities": build_stage_entities()}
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
                    "clip_path": "engine://motions/stage_timeline_camera",
                    "camera_clip_path": "",
                    "audio_path": "engine://audio/stage_timeline_tone.wav",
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
    write_bytes(os.path.join(CONTENT, "motions", "stage_timeline_camera.vmd"), build_vmd())
    rig = {
        "asset": {"version": "2.0", "generator": "scripts/generate_stage_timeline_scene.py"},
        "extras": {"mmd": {"bones": [], "morphs": []}},
    }
    write_bytes(
        os.path.join(CONTENT, "motions", "stage_timeline_rig.gltf"),
        (json.dumps(rig, indent=2, sort_keys=True) + "\n").encode("utf-8"),
    )
    write_bytes(os.path.join(CONTENT, "audio", "stage_timeline_tone.wav"), build_tone())
    path = os.path.join(ROOT, "tests", "scenes", "stage_timeline.scene.json")  # Test-only scene.
    write_scene(path, build_scene())
    print(f"Wrote {os.path.relpath(path, ROOT)}")


if __name__ == "__main__":
    main()
