"""Bakes the trial scene from the engine's own content into one file that both programs read.
usage: bake_scene.py <repo> <out file>"""
import io, json, struct, sys
import numpy as np
from PIL import Image

repo, out = sys.argv[1], sys.argv[2]
models = repo + '/games/showcase/content/models/'
SIZE = int(sys.argv[4]) if len(sys.argv) > 4 else 1024
COMPONENT = {5120: np.int8, 5121: np.uint8, 5122: np.int16, 5123: np.uint16, 5125: np.uint32, 5126: np.float32}
WIDTH = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4}

vertices, indices, meshes, materials, images, instances = [], [], [], [], [], []


def read_glb(path):
    data = open(path, 'rb').read()
    length = struct.unpack('<I', data[12:16])[0]
    return json.loads(data[20:20 + length]), data[20 + length + 8:]


def accessor(doc, blob, index):
    a = doc['accessors'][index]
    view = doc['bufferViews'][a['bufferView']]
    kind, width = np.dtype(COMPONENT[a['componentType']]), WIDTH[a['type']]
    start = view.get('byteOffset', 0) + a.get('byteOffset', 0)
    stride = view.get('byteStride', kind.itemsize * width)
    raw = np.lib.stride_tricks.as_strided(
        np.frombuffer(blob, np.uint8, offset=start, count=stride * (a['count'] - 1) + kind.itemsize * width),
        (a['count'], kind.itemsize * width), (stride, 1))
    values = np.ascontiguousarray(raw).view(kind).reshape(a['count'], width)
    if a.get('normalized'):
        return np.maximum(values.astype(np.float32) / np.iinfo(kind).max, -1)
    return values


def node_matrix(node):
    if 'matrix' in node:
        return np.array(node['matrix'], float).reshape(4, 4).T
    x, y, z, w = node.get('rotation', [0, 0, 0, 1])
    r = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                  [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                  [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
    m = np.eye(4)
    m[:3, :3] = r * np.array(node.get('scale', [1, 1, 1]))
    m[:3, 3] = node.get('translation', [0, 0, 0])
    return m


def add_image(doc, blob, texture, fallback):
    if texture is None:
        image = Image.new('RGB', (SIZE, SIZE), fallback)
    else:
        view = doc['bufferViews'][doc['images'][doc['textures'][texture['index']]['source']]['bufferView']]
        start = view.get('byteOffset', 0)
        image = Image.open(io.BytesIO(blob[start:start + view['byteLength']])).convert('RGB').resize((SIZE, SIZE), Image.LANCZOS)
    f = io.BytesIO()
    image.save(f, 'JPEG', quality=88, subsampling=0)
    images.append(f.getvalue())


def add_material(doc, blob, index):
    m = doc['materials'][index]
    pbr = m.get('pbrMetallicRoughness', {})
    print('  material', m.get('name'), {k: v for k, v in pbr.items() if 'Factor' in k})
    add_image(doc, blob, pbr.get('baseColorTexture'), (150, 150, 150))
    add_image(doc, blob, m.get('normalTexture'), (128, 128, 255))
    add_image(doc, blob, pbr.get('metallicRoughnessTexture'), (255, 180, 0))
    materials.append(dict(name=m.get('name', '?'), tint=float(np.mean(pbr.get('baseColorFactor', [1, 1, 1, 1])[:3])),
                          metallic=pbr.get('metallicFactor', 1.0)))
    return len(materials) - 1


def add_mesh(position, normal, uv, index, material):
    v = np.zeros((len(position), 12), np.float32)
    v[:, 0:3], v[:, 3:6], v[:, 10:12] = position, normal, uv
    first_index, base = sum(len(i) for i in indices), sum(len(x) for x in vertices)
    vertices.append(v)
    indices.append(index.astype(np.uint32).ravel())
    center = (position.min(0) + position.max(0)) / 2
    radius = float(np.linalg.norm(position - center, axis=1).max())
    meshes.append(dict(first_index=first_index, index_count=int(index.size), base_vertex=base,
                       center=[float(x) for x in center], radius=radius, material=material))
    return len(meshes) - 1


def add_model(name):
    doc, blob = read_glb(f'{models}{name}/{name}.glb')
    print(name)
    slots, made, parts = {}, {}, []

    def visit(index, parent):
        node = doc['nodes'][index]
        world = parent @ node_matrix(node)
        if 'mesh' in node:
            for p, primitive in enumerate(doc['meshes'][node['mesh']]['primitives']):
                key = (node['mesh'], p)
                if key not in made:
                    material = primitive['material']
                    if material not in slots:
                        slots[material] = add_material(doc, blob, material)
                    a = primitive['attributes']
                    made[key] = add_mesh(accessor(doc, blob, a['POSITION']).astype(np.float32),
                                         accessor(doc, blob, a['NORMAL']).astype(np.float32),
                                         accessor(doc, blob, a['TEXCOORD_0']).astype(np.float32),
                                         accessor(doc, blob, primitive['indices']), slots[material])
                parts.append((world, made[key]))
        for child in node.get('children', []):
            visit(child, world)

    for root in doc['scenes'][doc.get('scene', 0)]['nodes']:
        visit(root, np.eye(4))
    return parts


def place(parts, x, z, turn=0.0, scale=1.0, y=0.0, lay=0.0):
    c, s = np.cos(np.radians(turn)), np.sin(np.radians(turn))
    m = np.array([[c, 0, s, x], [0, 1, 0, y], [-s, 0, c, z], [0, 0, 0, 1]], float)
    a, b = np.cos(np.radians(lay)), np.sin(np.radians(lay))
    m = m @ np.array([[1, 0, 0, 0], [0, a, -b, 0], [0, b, a, 0], [0, 0, 0, 1]], float) @ np.diag([scale, scale, scale, 1])
    for world, mesh in parts:
        instances.append((m @ world, mesh))


def add_brick():
    # 0.24 x 0.07 x 0.115 m, 24 vertices; the uv shows one piece of the brick wall's texture per face.
    half = np.array([0.12, 0.035, 0.0575])
    p, n, t, i = [], [], [], []
    for axis in range(3):
        for sign in (-1, 1):
            u, v = (axis + 1) % 3, (axis + 2) % 3
            base = len(p)
            for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
                q = np.zeros(3)
                q[axis], q[u], q[v] = sign, a, b
                p.append(q * half)
                m = np.zeros(3)
                m[axis] = sign
                n.append(m)
                t.append([0.3 + q[u] * half[u] * 0.6, 0.3 + q[v] * half[v] * 0.6])
            order = [0, 1, 2, 0, 2, 3] if sign > 0 else [0, 2, 1, 0, 3, 2]
            i += [base + k for k in order]
    return np.array(p, np.float32), np.array(n, np.float32), np.array(t, np.float32), np.array(i)


nave = add_model('ruined_nave')
place(nave, 0, 0)
car, barrel = add_model('covered_car'), add_model('steel_barrel')
barrier, boulder = add_model('concrete_road_barrier_02'), add_model('boulder_01')
LAYOUT = json.load(open(sys.argv[3])) if len(sys.argv) > 3 else dict(car=[[0, 0, 0]], barrel=[], barrier=[], boulder=[])
for name, parts in (('car', car), ('barrel', barrel), ('barrier', barrier), ('boulder', boulder)):
    for e in LAYOUT[name]:
        place(parts, *e)
base_count = len(instances)

doc, blob = read_glb(repo + '/games/showcase/content/materials/library/brick/maps.glb')
brick = add_mesh(*add_brick(), add_material(doc, blob, 0))
W = LAYOUT.get('bricks', [[-10, 10, 0, 100, 100]])
rng = np.random.default_rng(7)
for x0, z0, turn, columns, rows in W:
    for row in range(rows):
        for column in range(columns):
            along = (column + 0.5 * (row % 2)) * 0.2425
            c, s = np.cos(np.radians(turn)), np.sin(np.radians(turn))
            wobble = np.radians(rng.normal(0, 0.9))
            r = np.array([[np.cos(wobble), 0, np.sin(wobble), along], [0, 1, 0, 0.035 + row * 0.0715], [-np.sin(wobble), 0, np.cos(wobble), rng.normal(0, 0.003)], [0, 0, 0, 1]])
            m = np.array([[c, 0, s, x0], [0, 1, 0, 0], [-s, 0, c, z0], [0, 0, 0, 1]]) @ r
            if rng.random() < 0.012 * row * row / rows or (row > rows * 0.6 and columns * 0.3 * (1 + np.sin(row * 0.7)) > column):
                continue
            instances.append((m, brick))


def read_hdr(path):
    f = open(path, 'rb')
    while f.readline().strip():
        pass
    line = f.readline().split()
    h, w = int(line[1]), int(line[3])
    data, at = np.frombuffer(f.read(), np.uint8), 0
    out_rows = np.zeros((h, w, 4), np.uint8)
    for y in range(h):
        at += 4
        for c in range(4):
            x = 0
            while x < w:
                n = int(data[at])
                if n > 128:
                    out_rows[y, x:x + n - 128, c] = data[at + 1]
                    x, at = x + n - 128, at + 2
                else:
                    out_rows[y, x:x + n, c] = data[at + 1:at + 1 + n]
                    x, at = x + n, at + 1 + n
    return out_rows[..., :3].astype(np.float32) * np.exp2(out_rows[..., 3:].astype(np.float32) - 136)


sky = read_hdr(repo + '/content/skies/kloppenheim_02_puresky_2k/kloppenheim_02_puresky_2k.hdr')
h, w = sky.shape[:2]
luminance = sky @ [0.2126, 0.7152, 0.0722]
y, x = np.unravel_index(luminance.argmax(), luminance.shape)


def direction(px, py, width, height):
    phi, theta = (px + 0.5) / width * 2 * np.pi - np.pi, (py + 0.5) / height * np.pi
    return np.stack([np.sin(theta) * np.sin(phi), np.cos(theta), -np.sin(theta) * np.cos(phi)], -1)


sun = direction(x, y, w, h)
print('sun', sun, 'sky max', luminance.max(), 'mean', luminance.mean())
threshold = 40 * np.median(luminance)
solid = (2 * np.pi / w) * (np.pi / h) * np.sin((np.arange(h) + 0.5) / h * np.pi)[:, None]
mask = luminance > threshold
sun_light = ((sky - np.median(sky, (0, 1))) * (mask * solid)[..., None]).sum((0, 1))
print('sun irradiance', sun_light)
soft = np.minimum(sky, threshold * sky / np.maximum(luminance, 1e-6)[..., None])
small = soft.reshape(256, h // 256, 512, w // 512, 3).mean((1, 3))
gx, gy = np.meshgrid(np.arange(512), np.arange(256))
dirs = direction(gx, gy, 512, 256)
area = (2 * np.pi / 512) * (np.pi / 256) * np.sin((gy + 0.5) / 256 * np.pi)
X, Y, Z = dirs[..., 0], dirs[..., 1], dirs[..., 2]
basis = np.stack([0.282095 + 0 * X, 0.488603 * Y, 0.488603 * Z, 0.488603 * X, 1.092548 * X * Y, 1.092548 * Y * Z,
                  0.315392 * (3 * Z * Z - 1), 1.092548 * X * Z, 0.546274 * (X * X - Y * Y)], -1)
band = np.array([1, 2 / 3, 2 / 3, 2 / 3, .25, .25, .25, .25, .25])
sh = np.einsum('ijk,ijc,ij->kc', basis, small, area) * band[:, None]

levels = [small]
source = small.reshape(64, 4, 128, 4, 3).mean((1, 3)).reshape(-1, 3)
sx, sy = np.meshgrid(np.arange(128), np.arange(64))
source_dirs, source_area = direction(sx, sy, 128, 64).reshape(-1, 3), (np.sin((sy + 0.5) / 64 * np.pi)).ravel()
MIPS = 6
for mip in range(1, MIPS):
    mw, mh = 512 >> mip, 256 >> mip
    rough = mip / (MIPS - 1)
    a2 = max(rough, 0.08) ** 4
    qx, qy = np.meshgrid(np.arange(mw), np.arange(mh))
    d = direction(qx, qy, mw, mh).reshape(-1, 3).astype(np.float32)
    result = np.zeros_like(d)
    for start in range(0, len(d), 2048):
        cos = np.clip(d[start:start + 2048] @ source_dirs.T, -1, 1)
        nh2 = (1 + cos) / 2
        weight = a2 / (nh2 * (a2 - 1) + 1) ** 2 * np.maximum(cos, 0) * source_area
        result[start:start + 2048] = (weight @ source) / np.maximum(weight.sum(1, keepdims=True), 1e-9)
    levels.append(result.reshape(mh, mw, 3))
half = [np.concatenate([l, np.ones(l.shape[:2] + (1,))], -1).astype(np.float16).tobytes() for l in levels]

inst = np.zeros((len(instances), 16), np.float32)
for i, (m, mesh) in enumerate(instances):
    inst[i, :12] = m[:3].ravel()
    material = materials[meshes[mesh]['material']]
    inst[i, 14:16] = material['tint'], material['metallic']
    inst[i, 12:14] = np.array([mesh, meshes[mesh]['material']], np.uint32).view(np.float32)
header = dict(vertices=sum(len(v) for v in vertices), indices=sum(len(i) for i in indices), instances=len(instances),
              base_instances=base_count, meshes=meshes, materials=materials, image_size=SIZE,
              image_bytes=[len(i) for i in images], env=[512, 256, MIPS], sun=[float(v) for v in sun],
              sun_light=[float(v) for v in sun_light], sh=[[float(c) for c in r] for r in sh])
text = json.dumps(header).encode()
text += b' ' * (-len(text) % 4)
with open(out, 'wb') as f:
    f.write(struct.pack('<I', len(text)) + text)
    for part in (*vertices, *indices, inst):
        f.write(part.tobytes())
    for part in half + images:
        f.write(part)
    print('bytes', f.tell(), {k: header[k] for k in ('vertices', 'indices', 'instances', 'base_instances')}, 'meshes', len(meshes))
