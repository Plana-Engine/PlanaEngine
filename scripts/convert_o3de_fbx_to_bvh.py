"""Converts the O3DE MotionMatching Gem sample takes (FBX) to BVH for scripts/retarget_humanoid_clips.py.

Runs inside Blender (4.4 or later, for layered actions):
  blender --background --factory-startup --python scripts/convert_o3de_fbx_to_bvh.py

Reads downloads/o3de_mm/*.fbx (from https://github.com/o3de/o3de/tree/development/Gems/MotionMatching/Assets/Animations)
and writes downloads/o3de_mm/bvh/<take>.bvh at 60 fps. The Crouching1 and OutofRange1 takes are skipped: the
mannequin's motion matching database has no crouch, and OutofRange1 walks off the capture volume.
"""

import os
import pathlib
import sys

import bpy

sys.dont_write_bytecode = True  # importing a sibling script must leave no __pycache__

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from downloads_directory import downloads_directory  # noqa: E402

SKIPPED_TAKES = ("Crouching1", "OutofRange1")
OUTPUT_FPS = 60


def action_fcurves(action) -> list:
    curves = []
    for layer in action.layers:
        for strip in layer.strips:
            for channel_bag in strip.channelbags:
                curves += list(channel_bag.fcurves)
    return curves


def convert(source: pathlib.Path, output: pathlib.Path) -> None:
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.fps, scene.render.fps_base = 30, 1.0
    bpy.ops.import_scene.fbx(filepath=str(source))
    armature = next(item for item in bpy.data.objects if item.type == "ARMATURE")
    curves = action_fcurves(armature.animation_data.action)
    # The importer puts the takes' 60 Hz keys one per frame on the file's own timeline (25 fps): stretch them onto whole
    # frames of a 60 fps timeline so the BVH plays at the captured speed.
    stretch = OUTPUT_FPS / (scene.render.fps / scene.render.fps_base)
    for curve in curves:
        for point in curve.keyframe_points:
            for handle in (point.co, point.handle_left, point.handle_right):
                handle.x = 1.0 + (handle.x - 1.0) * stretch
        curve.update()
    scene.render.fps, scene.render.fps_base = OUTPUT_FPS, 1.0
    last_frame = int(round(max(point.co.x for curve in curves for point in curve.keyframe_points)))
    bpy.context.view_layer.objects.active = armature
    armature.select_set(True)
    bpy.ops.export_anim.bvh(filepath=str(output), frame_start=1, frame_end=last_frame, rotate_mode="NATIVE")
    print(f"[o3de] {source.name} -> {output.name} ({last_frame} frames at {OUTPUT_FPS} fps)")


def main() -> None:
    source_directory = downloads_directory() / "o3de_mm"
    output_directory = source_directory / "bvh"
    os.makedirs(output_directory, exist_ok=True)
    for source in sorted(source_directory.glob("*.fbx")):
        if source.stem.startswith(SKIPPED_TAKES):
            continue
        convert(source, output_directory / f"{source.stem}.bvh")


main()
