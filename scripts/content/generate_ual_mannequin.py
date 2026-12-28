#!/usr/bin/env python3
"""Builds the standard mannequin (`engine/content/models/ual_mannequin/ual_mannequin.glb`) from Quaternius Universal
Animation Library 1 Standard (CC0, https://quaternius.itch.io/universal-animation-library, Unreal-Godot GLB).

The source file is not in the repository: it is the same download scripts/content/retarget_humanoid_clips.py reads,
downloads/ual/UAL1_Standard.glb (gitignored; see scripts/content/humanoid_clip_sources.json). This script keeps its
mannequin mesh, materials and 65-joint UE-named skeleton, drops the animations (it plays the clips of the standard
animation skeleton, mpfb2_human, through humanoid retargeting) and scales the whole figure uniformly to HEIGHT_M, so it
fits the default character capsule (CharacterControllerComponent, 1.8 m).

Usage: python scripts/content/generate_ual_mannequin.py
"""

import json
import pathlib
import struct
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from downloads_directory import downloads_directory  # noqa: E402
from no_arguments import refuse_arguments  # noqa: E402

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE_PATH = downloads_directory() / "ual" / "UAL1_Standard.glb"
OUTPUT_PATH = REPO_ROOT / "engine/content" / "models" / "ual_mannequin" / "ual_mannequin.glb"
HEIGHT_M = 1.75

COMPONENT_SIZE = {5120: 1, 5121: 1, 5122: 2, 5123: 2, 5125: 4, 5126: 4}
TYPE_COUNT = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def read_glb(path: pathlib.Path) -> tuple[dict, bytes]:
    data = path.read_bytes()
    json_length = struct.unpack_from("<I", data, 12)[0]
    document = json.loads(data[20 : 20 + json_length])
    bin_offset = 20 + json_length
    bin_length = struct.unpack_from("<I", data, bin_offset)[0]
    return document, data[bin_offset + 8 : bin_offset + 8 + bin_length]


def accessor_floats(document: dict, blob: bytes, index: int) -> list[float]:
    accessor = document["accessors"][index]
    view = document["bufferViews"][accessor["bufferView"]]
    if accessor["componentType"] != 5126 or view.get("byteStride"):
        raise ValueError(f"accessor {index}: expected tightly packed floats")
    count = accessor["count"] * TYPE_COUNT[accessor["type"]]
    offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
    return list(struct.unpack_from(f"<{count}f", blob, offset))


def accessor_bytes(document: dict, blob: bytes, index: int) -> bytes:
    accessor = document["accessors"][index]
    view = document["bufferViews"][accessor["bufferView"]]
    if view.get("byteStride"):
        raise ValueError(f"accessor {index}: interleaved data is not supported")
    size = accessor["count"] * TYPE_COUNT[accessor["type"]] * COMPONENT_SIZE[accessor["componentType"]]
    offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
    return blob[offset : offset + size]


def main() -> None:
    if not SOURCE_PATH.exists():
        raise SystemExit(
            f"Missing {SOURCE_PATH}: download UAL1 Standard (see scripts/content/humanoid_clip_sources.json)."
        )
    source, blob = read_glb(SOURCE_PATH)
    if len(source["meshes"]) != 1 or len(source["skins"]) != 1:
        raise SystemExit("Expected one mesh and one skin in the source file.")

    position_indices = [p["attributes"]["POSITION"] for p in source["meshes"][0]["primitives"]]
    min_y = min(source["accessors"][i]["min"][1] for i in position_indices)
    max_y = max(source["accessors"][i]["max"][1] for i in position_indices)
    scale = HEIGHT_M / (max_y - min_y)

    out_blob = bytearray()
    out_views: list[dict] = []
    out_accessors: list[dict] = []
    remap: dict[int, int] = {}

    def copy_accessor(index: int, payload: bytes | None = None, target: int | None = None) -> int:
        if index in remap:
            return remap[index]
        accessor = dict(source["accessors"][index])
        raw = payload if payload is not None else accessor_bytes(source, blob, index)
        while len(out_blob) % 4:
            out_blob.append(0)
        view = {"buffer": 0, "byteOffset": len(out_blob), "byteLength": len(raw)}
        if target is not None:
            view["target"] = target
        out_blob.extend(raw)
        out_views.append(view)
        accessor["bufferView"] = len(out_views) - 1
        accessor.pop("byteOffset", None)
        out_accessors.append(accessor)
        remap[index] = len(out_accessors) - 1
        return remap[index]

    meshes = []
    for mesh in source["meshes"]:
        primitives = []
        for primitive in mesh["primitives"]:
            attributes = {}
            for name, index in primitive["attributes"].items():
                payload = None
                if name == "POSITION":
                    values = [v * scale for v in accessor_floats(source, blob, index)]
                    payload = struct.pack(f"<{len(values)}f", *values)
                attributes[name] = copy_accessor(index, payload, 34962)
                if name == "POSITION":
                    accessor = out_accessors[attributes[name]]
                    accessor["min"] = [v * scale for v in accessor["min"]]
                    accessor["max"] = [v * scale for v in accessor["max"]]
            primitives.append(
                {
                    "attributes": attributes,
                    "indices": copy_accessor(primitive["indices"], None, 34963),
                    "material": primitive["material"],
                    "mode": primitive.get("mode", 4),
                }
            )
        meshes.append({"name": mesh["name"], "primitives": primitives})

    skin = dict(source["skins"][0])
    matrices = accessor_floats(source, blob, skin["inverseBindMatrices"])
    for start in range(0, len(matrices), 16):
        for column_row in (12, 13, 14):  # Column-major: the translation is the fourth column.
            matrices[start + column_row] *= scale
    skin["inverseBindMatrices"] = copy_accessor(
        skin["inverseBindMatrices"], struct.pack(f"<{len(matrices)}f", *matrices)
    )

    nodes = []
    for node in source["nodes"]:
        node = dict(node)
        if "translation" in node:
            node["translation"] = [v * scale for v in node["translation"]]
        nodes.append(node)

    while len(out_blob) % 4:
        out_blob.append(0)
    document = {
        "asset": {
            "version": "2.0",
            "generator": "scripts/content/generate_ual_mannequin.py",
            "copyright": "Quaternius Universal Animation Library, CC0 1.0",
        },
        "scene": 0,
        "scenes": source["scenes"],
        "nodes": nodes,
        "meshes": meshes,
        "materials": source["materials"],
        "skins": [skin],
        "accessors": out_accessors,
        "bufferViews": out_views,
        "buffers": [{"byteLength": len(out_blob)}],
    }
    json_bytes = json.dumps(document, separators=(",", ":")).encode()
    json_bytes += b" " * (-len(json_bytes) % 4)
    total = 12 + 8 + len(json_bytes) + 8 + len(out_blob)
    glb = struct.pack("<III", 0x46546C67, 2, total)
    glb += struct.pack("<II", len(json_bytes), 0x4E4F534A) + json_bytes
    glb += struct.pack("<II", len(out_blob), 0x004E4942) + bytes(out_blob)
    OUTPUT_PATH.parent.mkdir(parents=True, exist_ok=True)
    OUTPUT_PATH.write_bytes(glb)
    print(f"[ual_mannequin] Wrote {OUTPUT_PATH} ({len(glb) / 1024:.1f} KB, scale {scale:.4f}, height {HEIGHT_M} m)")


if __name__ == "__main__":
    refuse_arguments(__doc__)
    main()
