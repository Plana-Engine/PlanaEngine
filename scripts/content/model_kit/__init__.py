# SPDX-License-Identifier: GPL-3.0-or-later
"""What every recipe is built from. A model goes through five steps, one module each:

  shapes.py    closed solids: rings, boxes, booleans, chips knocked off an edge
  sculpt.py    all parts as one dense mesh, moved point by point along its normals (about a million points)
  fields.py    the numbers that move and color it: noise, scanned heights, smooth steps (no Blender in here)
  surface.py   color, normal, roughness and metal of the dense mesh, from scans laid along each part
  bake.py      the mesh the game draws, with that surface baked into its textures

Lengths are meters and +Z is up, as in Blender; the .glb export turns that into the engine's axes, and -Y becomes the
front (local -Z).

This package imports Blender (`bpy`), which is GPL, so it, make_model.py and the recipes are GPL too (LICENSE.txt). A
release hands them out as readable scripts that the person's own Blender runs. The engine never loads them, and no game
package contains them. The models they make are not GPL: what Blender writes belongs to whoever made it.
"""
