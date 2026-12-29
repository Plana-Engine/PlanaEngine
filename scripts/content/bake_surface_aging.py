"""Bakes where a model rusts, stains and gets dirty into one texture that LayeredSurface.slang reads.

Run it again after a model changed: it looks at the shapes in the .glb files, writes the second UV set of the models
that wear the texture and the texture itself. surface_aging_recipes.json says which models share a texture, which
other models only wear it (wearers), and how much the boards or slabs of a model differ in color (piece_tones).

    python3 -B scripts/content/bake_surface_aging.py --game samples/showcase
"""

import argparse
import json
from pathlib import Path

from surface_aging_fields import aging_channels, write_texture
from surface_aging_mesh import GlbMesh, chart_coordinates, component_labels, height_map, piece_tones

RECIPES_PATH = Path(__file__).with_name("surface_aging_recipes.json")


def bake(recipe, content_directory):
    models_directory = content_directory / recipe["models_directory"]
    names = [*recipe["models"], *recipe["occluders"]]
    meshes = {name: GlbMesh(models_directory / name / f"{name}.glb") for name in names}
    labels = {name: component_labels(mesh) for name, mesh in meshes.items()}
    images = []
    placed = []
    first_row = 0
    for chart in recipe["charts"]:
        width = recipe["width"]
        metres_per_texel = (chart["right"][1] - chart["right"][0]) / width
        height = round((chart["up"][1] - chart["up"][0]) / metres_per_texel / 4) * 4
        heights, owners = height_map(chart, [(meshes[name], labels[name]) for name in names], width, height)
        materials = [recipe["models"].get(name) for name in names]
        images.append(aging_channels(chart, heights, owners, materials, metres_per_texel))
        placed.append((chart, heights, first_row))
        first_row += height
    size = write_texture(content_directory / recipe["output"], images)
    for name in recipe["models"]:
        meshes[name].write_second_uv(chart_coordinates(meshes[name], labels[name], placed, first_row))
    for name in recipe.get("wearers", []):
        mesh = GlbMesh(models_directory / name / f"{name}.glb")
        mesh.write_second_uv(chart_coordinates(mesh, component_labels(mesh), placed, first_row))
    for name, spread in recipe.get("piece_tones", {}).items():
        meshes[name].write_colors(piece_tones(labels[name], spread))
    return size


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game", type=Path, required=True, help="folder of the game, such as samples/showcase")
    parser.add_argument("--only", help="bake one recipe")
    arguments = parser.parse_args()
    recipes = json.loads(RECIPES_PATH.read_text(encoding="utf-8"))
    for name, recipe in recipes.items():
        if arguments.only in (None, name):
            size = bake(recipe, arguments.game / "content")
            print(f"{name}: {recipe['output']}, {size / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
