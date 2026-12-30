# SPDX-License-Identifier: GPL-3.0-or-later
"""Run by bake.py in a Blender of its own: takes the points and quads of a part from an .npz file, and writes the points
and triangles of a simpler one to it."""

import pathlib
import sys

import bpy
import numpy as np

sys.dont_write_bytecode = True
sys.path.insert(0, str(pathlib.Path(__file__).parents[1]))
from model_kit import shapes  # noqa: E402

file = sys.argv[-1]
with np.load(file) as part:
    points, quads, triangle_count = part["points"], part["quads"], int(part["triangle_count"])
bpy.ops.wm.read_factory_settings(use_empty=True)
mesh = bpy.data.meshes.new("part")
mesh.from_pydata(points.tolist(), [], quads.tolist())
part = shapes.add_object(mesh)
shapes.apply_modifier(part, "DECIMATE", ratio=min(1.0, triangle_count / (2 * len(quads))))
shapes.apply_modifier(part, "TRIANGULATE")
part.data.validate()  # collapsing edges can leave two triangles on the same corners
np.savez(file, points=shapes.read_points(part.data), triangles=shapes.read_faces(part.data, 3))
