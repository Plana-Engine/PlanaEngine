"""The names of a glTF model's meshes in asset keys: hero.glb/mesh_Body."""

from __future__ import annotations

import functools
import json
import re
import struct
from pathlib import Path


@functools.cache
def mesh_parts(model: Path) -> list[str]:
    """As the cooker names them: name_parts in tools/cooker/src/files.rs. Empty for another file than a glTF model."""
    if model.suffix.lower() not in (".gltf", ".glb", ".vrm") or not model.is_file():
        return []
    data = model.read_bytes()
    if data.startswith(b"glTF"):
        (length,) = struct.unpack_from("<I", data, 12)
        data = data[20 : 20 + length]
    parts: list[str] = []
    copies: dict[str, int] = {}
    for index, mesh in enumerate(json.loads(data).get("meshes", []) if data else []):
        name = re.sub(r"[ .]", "_", mesh.get("name", ""))
        wanted = re.sub(r"[^A-Za-z0-9_-]", "", name) or str(index)
        chosen = wanted
        while chosen in copies:
            copies[wanted] += 1
            chosen = f"{wanted}_{copies[wanted]}"
        copies[chosen] = 0
        parts.append(f"mesh_{chosen}")
    return parts
