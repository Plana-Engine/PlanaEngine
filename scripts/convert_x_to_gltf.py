#!/usr/bin/env python3
"""Converts a DirectX text .x model (MMD accessories and stages) into a static glTF 2.0 mesh.

LOCAL-ONLY TOOL: most MMD stages forbid or limit redistribution. Point --output at an ignored path
(`content/local/models/<asset>/converted/`) and never commit the results.

What it produces:
  <name>.gltf / <name>.bin   one static mesh, one primitive per .x material (no skin, no morphs)
  tex_<n>.<ext>              textures copied under ASCII names (BMP / TGA converted to PNG)

Reads text .x files only (`xof 0302txt` / `0303txt`); binary and compressed .x files are rejected.
Supported objects: Frame (with FrameTransformMatrix, nested), Mesh, MeshNormals, MeshTextureCoords,
MeshMaterialList with inline or referenced Material blocks, TextureFilename (an MMD "tex.png*sphere.sph"
pair keeps the main texture). Everything else (templates, Header, animation) is skipped.

Conventions: the same frame change as scripts/convert_pmx_to_gltf.py (MMD left-handed, ~0.08 m per
unit -> glTF right-handed meters, Z negated, triangle winding flipped), so a converted stage lines up
with a PMX model converted from the same pack. Polygons are fanned into triangles.

Usage:
  python scripts/convert_x_to_gltf.py --input <stage.x> --output <dir> --name <ascii_name>
"""

import argparse
import json
import os
import re
import shutil
import struct
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bmp_tga_to_png  # noqa: E402
from convert_pmx_to_gltf import BinaryBuilder, png_has_alpha, to_gltf_vector  # noqa: E402

_TOKEN = re.compile(r'"(?:[^"\\]|\\.)*"|[{}]|[^\s;,{}"]+')
_NUMBER = re.compile(r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?$")


class XObject:
    def __init__(self, kind, name):
        self.kind = kind
        self.name = name
        self.values = []  # numbers (float) and strings, in file order
        self.children = []  # XObject, or ("ref", name) for a {Name} reference


def _tokens(text):
    for match in _TOKEN.finditer(text):
        token = match.group(0)
        if token.startswith('"'):
            yield ("str", token[1:-1].replace("\\\\", "\\"))
        elif token in "{}":
            yield (token, token)
        elif _NUMBER.match(token):
            yield ("num", float(token))
        else:
            yield ("id", token)


def _starts_object(tokens, index):
    """True when tokens[index] is a type name followed by '{' or by an object name and '{'."""
    if index + 1 < len(tokens) and tokens[index + 1][0] == "{":
        return True
    return index + 2 < len(tokens) and tokens[index + 1][0] in ("id", "num") and tokens[index + 2][0] == "{"


def parse_x(text):
    """Returns the top-level data objects of a text .x file (templates skipped)."""
    if not text.startswith("xof ") or text[8:11] != "txt":
        raise ValueError("only text .x files are supported (header must be 'xof ....txt')")
    tokens = list(_tokens(text[16:]))
    position = 0

    def skip_block(start):
        """Skips from start to just past the block's closing brace (start may be the keyword before '{')."""
        depth, index, opened = 0, start, False
        while index < len(tokens):
            kind = tokens[index][0]
            if kind == "{":
                depth += 1
                opened = True
            elif kind == "}":
                depth -= 1
            index += 1
            if opened and depth == 0:
                return index
        raise ValueError("unbalanced braces in .x file")

    def parse_object(index):
        """tokens[index] is the type identifier; returns (object, next index)."""
        kind = tokens[index][1]
        index += 1
        name = ""
        if tokens[index][0] in ("id", "num"):
            name = str(tokens[index][1])
            index += 1
        if tokens[index][0] != "{":
            raise ValueError(f"expected '{{' after {kind}")
        index += 1
        data_object = XObject(kind, name)
        while tokens[index][0] != "}":
            token_kind, value = tokens[index]
            if token_kind == "{":  # {Name} reference (or {<guid>} which we ignore)
                end = skip_block(index)
                inner = tokens[index + 1 : end - 1]
                if len(inner) == 1 and inner[0][0] == "id":
                    data_object.children.append(("ref", inner[0][1]))
                index = end
            elif token_kind == "id" and _starts_object(tokens, index):
                if value == "template":
                    index = skip_block(index)
                else:
                    child, index = parse_object(index)
                    data_object.children.append(child)
            elif token_kind in ("num", "str"):
                data_object.values.append(value)
                index += 1
            else:
                index += 1  # stray identifier (e.g. a guid fragment); ignore
        return data_object, index + 1

    objects = []
    while position < len(tokens):
        kind, value = tokens[position]
        if kind == "id" and value == "template":
            position = skip_block(position)
        elif kind == "id":
            data_object, position = parse_object(position)
            objects.append(data_object)
        else:
            position += 1
    return objects


# ---------------------------------------------------------------------------------------------- mesh data
def _ints(values, start, count):
    return [int(v) for v in values[start : start + count]], start + count


def _faces(values, start):
    """Reads `count; n;i,j,k;, ...` and returns (list of index lists, next position)."""
    count = int(values[start])
    position = start + 1
    faces = []
    for _ in range(count):
        size = int(values[position])
        indices, position = _ints(values, position + 1, size)
        faces.append(indices)
    return faces, position


def _matrix_multiply(a, b):
    """Row-major 4x4 product a * b (DirectX row-vector convention: v' = v * M)."""
    return [sum(a[r * 4 + k] * b[k * 4 + c] for k in range(4)) for r in range(4) for c in range(4)]


IDENTITY = [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0]


def _transform_point(m, p):
    x, y, z = p
    return (
        x * m[0] + y * m[4] + z * m[8] + m[12],
        x * m[1] + y * m[5] + z * m[9] + m[13],
        x * m[2] + y * m[6] + z * m[10] + m[14],
    )


def _transform_normal(m, n):
    # Frames in MMD stages are rigid / uniformly scaled, so the upper 3x3 works for normals.
    x, y, z = n
    out = (x * m[0] + y * m[4] + z * m[8], x * m[1] + y * m[5] + z * m[9], x * m[2] + y * m[6] + z * m[10])
    length = (out[0] ** 2 + out[1] ** 2 + out[2] ** 2) ** 0.5
    return tuple(c / length for c in out) if length > 1e-12 else (0.0, 1.0, 0.0)


class Material:
    def __init__(self, data_object):
        v = data_object.values
        self.name = data_object.name
        self.diffuse = tuple(float(c) for c in v[0:4]) if len(v) >= 4 else (0.8, 0.8, 0.8, 1.0)
        self.texture = ""
        for child in data_object.children:
            if isinstance(child, XObject) and child.kind == "TextureFilename" and child.values:
                # MMD writes "main.png*sphere.sph"; keep the part that is not a sphere map.
                parts = [part for part in str(child.values[0]).split("*") if part]
                main = [part for part in parts if os.path.splitext(part)[1].lower() not in (".sph", ".spa")]
                self.texture = main[0] if main else ""


def collect_meshes(objects):
    """Yields (Mesh object, world matrix) for every mesh, walking nested frames."""

    def walk(data_object, matrix):
        if data_object.kind == "Mesh":
            yield data_object, matrix
            return
        if data_object.kind != "Frame":
            return
        local = IDENTITY
        for child in data_object.children:
            if isinstance(child, XObject) and child.kind == "FrameTransformMatrix" and len(child.values) >= 16:
                local = [float(v) for v in child.values[:16]]
        world = _matrix_multiply(local, matrix)
        for child in data_object.children:
            if isinstance(child, XObject):
                yield from walk(child, world)

    for data_object in objects:
        yield from walk(data_object, IDENTITY)


def read_mesh(mesh, matrix, named_materials):
    values = mesh.values
    vertex_count = int(values[0])
    positions = [_transform_point(matrix, tuple(values[1 + i * 3 : 4 + i * 3])) for i in range(vertex_count)]
    faces, _ = _faces(values, 1 + vertex_count * 3)

    normals, normal_faces, uvs = None, None, None
    face_materials, materials = [0] * len(faces), [Material(XObject("Material", "default"))]
    for child in mesh.children:
        if not isinstance(child, XObject):
            continue
        if child.kind == "MeshNormals":
            count = int(child.values[0])
            normals = [_transform_normal(matrix, tuple(child.values[1 + i * 3 : 4 + i * 3])) for i in range(count)]
            normal_faces, _ = _faces(child.values, 1 + count * 3)
        elif child.kind == "MeshTextureCoords":
            count = int(child.values[0])
            uvs = [(float(child.values[1 + i * 2]), float(child.values[2 + i * 2])) for i in range(count)]
        elif child.kind == "MeshMaterialList":
            material_count = int(child.values[0])
            face_count = int(child.values[1])
            indices, _ = _ints(child.values, 2, face_count)
            # A single index means "all faces use it".
            face_materials = indices if face_count == len(faces) else [indices[0] if indices else 0] * len(faces)
            materials = []
            for entry in child.children:
                if isinstance(entry, XObject) and entry.kind == "Material":
                    materials.append(Material(entry))
                elif isinstance(entry, tuple) and entry[1] in named_materials:
                    materials.append(named_materials[entry[1]])
            if len(materials) < material_count:
                print(f"warning: mesh lists {material_count} materials but defines {len(materials)}", file=sys.stderr)
    if normal_faces is not None and len(normal_faces) != len(faces):
        normals, normal_faces = None, None
    return positions, faces, normals, normal_faces, uvs, face_materials, materials


# ---------------------------------------------------------------------------------------------- convert
def convert(input_path, output_directory, name):
    with open(input_path, "rb") as handle:
        raw = handle.read()
    text = raw.decode("cp932", errors="replace")
    objects = parse_x(text)
    named_materials = {
        data_object.name: Material(data_object)
        for data_object in objects
        if data_object.kind == "Material" and data_object.name
    }
    meshes = list(collect_meshes(objects))
    if not meshes:
        raise ValueError("no Mesh found")
    os.makedirs(output_directory, exist_ok=True)
    source_directory = os.path.dirname(os.path.abspath(input_path))

    builder = BinaryBuilder()
    texture_uris = {}  # relative path -> (uri, local file) or None when missing

    def texture_for(relative):
        if not relative:
            return None
        if relative in texture_uris:
            return texture_uris[relative]
        source = os.path.join(source_directory, relative.replace("\\", os.sep))
        extension = os.path.splitext(source)[1].lower()
        entry = None
        index = len(texture_uris)
        if not os.path.isfile(source):
            print(f"warning: texture {relative} not found; materials using it get no texture", file=sys.stderr)
        elif extension in (".png", ".jpg", ".jpeg"):
            uri = f"tex_{index}{extension}"
            shutil.copyfile(source, os.path.join(output_directory, uri))
            entry = (uri, source)
        elif extension in (".bmp", ".tga"):
            uri = f"tex_{index}.png"
            target = os.path.join(output_directory, uri)
            try:
                bmp_tga_to_png.convert_file(source, target)
                entry = (uri, target)
            except (ValueError, IndexError, struct.error) as error:
                print(f"warning: texture {relative} could not be converted to PNG ({error})", file=sys.stderr)
        else:
            print(f"warning: texture {relative} has an unsupported format", file=sys.stderr)
        texture_uris[relative] = entry
        return entry

    gltf_materials, gltf_textures, gltf_images, image_of_uri, primitives = [], [], [], {}, []
    winding_agree = winding_total = 0
    report = []
    for mesh_index, (mesh, matrix) in enumerate(meshes):
        positions, faces, normals, normal_faces, uvs, face_materials, materials = read_mesh(
            mesh, matrix, named_materials
        )
        by_material = {}
        for face_index in range(len(faces)):
            by_material.setdefault(face_materials[face_index], []).append(face_index)
        for material_index in sorted(by_material):
            material = materials[material_index] if material_index < len(materials) else materials[0]
            remap, order, local_indices = {}, [], []
            for face_index in by_material[material_index]:
                face = faces[face_index]
                normal_face = normal_faces[face_index] if normal_faces is not None else None
                corners = [
                    (face[i], normal_face[i] if normal_face is not None and i < len(normal_face) else -1)
                    for i in range(len(face))
                ]
                for k in range(1, len(corners) - 1):
                    a, b, c = corners[0], corners[k], corners[k + 1]
                    if normals is not None and a[1] >= 0:
                        pa, pb, pc = positions[a[0]], positions[b[0]], positions[c[0]]
                        e1 = [pb[i] - pa[i] for i in range(3)]
                        e2 = [pc[i] - pa[i] for i in range(3)]
                        cross = (
                            e1[1] * e2[2] - e1[2] * e2[1],
                            e1[2] * e2[0] - e1[0] * e2[2],
                            e1[0] * e2[1] - e1[1] * e2[0],
                        )
                        n = normals[a[1]]
                        winding_total += 1
                        winding_agree += (cross[0] * n[0] + cross[1] * n[1] + cross[2] * n[2]) > 0.0
                    for corner in (a, c, b):  # flipped winding for the Z-negated right-handed frame
                        if corner not in remap:
                            remap[corner] = len(order)
                            order.append(corner)
                        local_indices.append(remap[corner])
            if not local_indices:
                continue

            out_positions = [to_gltf_vector(positions[p]) for p, _ in order]
            attributes = {
                "POSITION": builder.add_accessor(
                    b"".join(struct.pack("<3f", *p) for p in out_positions),
                    5126,
                    len(order),
                    "VEC3",
                    34962,
                    {
                        "min": [min(p[i] for p in out_positions) for i in range(3)],
                        "max": [max(p[i] for p in out_positions) for i in range(3)],
                    },
                ),
            }
            if normals is not None:
                attributes["NORMAL"] = builder.add_accessor(
                    b"".join(
                        struct.pack("<3f", *to_gltf_vector(normals[n] if n >= 0 else (0.0, 1.0, 0.0), 1.0))
                        for _, n in order
                    ),
                    5126,
                    len(order),
                    "VEC3",
                    34962,
                )
            if uvs is not None:
                attributes["TEXCOORD_0"] = builder.add_accessor(
                    b"".join(struct.pack("<2f", *(uvs[p] if p < len(uvs) else (0.0, 0.0))) for p, _ in order),
                    5126,
                    len(order),
                    "VEC2",
                    34962,
                )

            texture = texture_for(material.texture) if uvs is not None else None
            is_blend = material.diffuse[3] < 0.99
            has_alpha = texture is not None and png_has_alpha(texture[1])
            gltf_name = f"x_mat_{len(gltf_materials):02d}"
            gltf_material = {
                "name": gltf_name,
                "pbrMetallicRoughness": {
                    "baseColorFactor": list(material.diffuse),
                    "metallicFactor": 0.0,
                    "roughnessFactor": 0.85,
                },
                # Cut-out foliage and see-through parts are drawn from both sides, like MMD does for them.
                "doubleSided": is_blend or has_alpha,
            }
            if is_blend:
                gltf_material["alphaMode"] = "BLEND"
            elif has_alpha:
                gltf_material["alphaMode"] = "MASK"
                gltf_material["alphaCutoff"] = 0.5
            if texture is not None:
                if texture[0] not in image_of_uri:
                    gltf_images.append({"uri": texture[0]})
                    gltf_textures.append({"source": len(gltf_images) - 1, "sampler": 0})
                    image_of_uri[texture[0]] = len(gltf_textures) - 1
                gltf_material["pbrMetallicRoughness"]["baseColorTexture"] = {"index": image_of_uri[texture[0]]}
            gltf_materials.append(gltf_material)
            primitives.append(
                {
                    "attributes": attributes,
                    "indices": builder.add_accessor(
                        struct.pack(f"<{len(local_indices)}I", *local_indices),
                        5125,
                        len(local_indices),
                        "SCALAR",
                        34963,
                    ),
                    "material": len(gltf_materials) - 1,
                }
            )
            report.append(
                (
                    mesh_index,
                    material_index,
                    gltf_name,
                    len(order),
                    len(local_indices) // 3,
                    gltf_material.get("alphaMode", "OPAQUE"),
                    material.texture or "-",
                )
            )

    gltf = {
        "asset": {"version": "2.0", "generator": "PlanaEngine scripts/convert_x_to_gltf.py"},
        "scene": 0,
        "scenes": [{"name": name, "nodes": [0]}],
        "nodes": [{"name": name, "mesh": 0}],
        "meshes": [{"name": name, "primitives": primitives}],
        "materials": gltf_materials,
        "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
        "buffers": [{"uri": name + ".bin", "byteLength": len(builder.data)}],
        "bufferViews": builder.views,
        "accessors": builder.accessors,
    }
    if gltf_textures:
        gltf["textures"] = gltf_textures
        gltf["images"] = gltf_images
    with open(os.path.join(output_directory, name + ".bin"), "wb") as handle:
        handle.write(bytes(builder.data))
    with open(os.path.join(output_directory, name + ".gltf"), "w", encoding="utf-8", newline="\n") as handle:
        json.dump(gltf, handle, ensure_ascii=False)

    print(f"[convert_x_to_gltf] {os.path.basename(input_path)}: {len(meshes)} meshes, {len(primitives)} primitives")
    if winding_total:
        # Stored normals should face the same way as the clockwise (DirectX / MMD) winding.
        print(f"  winding check: {winding_agree}/{winding_total} triangles agree with their stored normal")
    for row in report:
        mesh, material, gltf_name, vertices, triangles, alpha, texture = row
        print(
            f"  mesh {mesh} mat {material:2d} -> {gltf_name!s:<10} verts={vertices:6d} tris={triangles:6d} "
            f"alpha={alpha!s:<6} tex={texture}"
        )
    return gltf


def main():
    # A Japanese file name in the log cannot be encoded in a non-UTF-8 code page (cp949 on Korean Windows).
    sys.stdout.reconfigure(errors="backslashreplace")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--input", required=True, help="Source text .x file")
    parser.add_argument("--output", required=True, help="Output directory (use an ignored content/local/models path)")
    parser.add_argument("--name", required=True, help="ASCII base name for the generated files")
    args = parser.parse_args()
    convert(args.input, args.output, args.name)


if __name__ == "__main__":
    main()
