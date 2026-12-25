"""The parts of the city alley level that no CC0 library has in the needed size: ground, kerbs, overhead cables,
awning, sign and the rooms behind the windows. fetch_city_alley.py builds and cooks them.

Everything here is in the engine's axes (+Y up, an entity faces -Z, meters); write_kit() turns it to glTF's.
"""

import functools
import json
import math
import random
import struct

HALF_ROAD_M = 2.1
HALF_ALLEY_M = 2.9
ALLEY_NEAR_Z = 13.0
ALLEY_FAR_Z = -14.0
STREET_END_M = 20.9  # From the alley to the houses that close the streets across its ends.
KERB_HEIGHT_M = 0.12
WATER_Y = -0.009
MANHOLE = (0.55, 3.4)  # x and z

ASPHALT_TILE_M = 2.5
PAVEMENT_TILE_M = 1.6


class Part:
    """One mesh: triangles per material name."""

    def __init__(self):
        self.primitives = {}

    def quad(self, material, corners, uvs=((0, 0), (1, 0), (1, 1), (0, 1))):
        """Corners run counter-clockwise seen from the front."""
        a, b, _, d = corners
        normal = unit(cross(sub(b, a), sub(d, a)))
        self.mesh(material, corners, [normal] * 4, uvs, [0, 1, 2, 0, 2, 3])

    def mesh(self, material, positions, normals, uvs, indices):
        target = self.primitives.setdefault(material, ([], [], [], []))
        base = len(target[0])
        target[0].extend(positions)
        target[1].extend(normals)
        target[2].extend(uvs)
        target[3].extend(base + index for index in indices)

    def box(self, material, low, high, uv_per_m=1.0):
        (x0, y0, z0), (x1, y1, z1) = low, high
        for corners, axes in (
            (((x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)), (0, 1)),
            (((x1, y0, z0), (x0, y0, z0), (x0, y1, z0), (x1, y1, z0)), (0, 1)),
            (((x1, y0, z1), (x1, y0, z0), (x1, y1, z0), (x1, y1, z1)), (2, 1)),
            (((x0, y0, z0), (x0, y0, z1), (x0, y1, z1), (x0, y1, z0)), (2, 1)),
            (((x0, y1, z1), (x1, y1, z1), (x1, y1, z0), (x0, y1, z0)), (0, 2)),
            (((x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1)), (0, 2)),
        ):
            uvs = [(corner[axes[0]] * uv_per_m, -corner[axes[1]] * uv_per_m) for corner in corners]
            self.quad(material, corners, uvs)

    def tube(self, material, points, radius, sides=8):
        rings, normals, uvs, indices = [], [], [], []
        for index, point in enumerate(points):
            before, after = points[max(index - 1, 0)], points[min(index + 1, len(points) - 1)]
            along = unit(sub(after, before))
            side = unit(cross(along, (0.0, 1.0, 0.0) if abs(along[1]) < 0.9 else (1.0, 0.0, 0.0)))
            up = cross(side, along)
            for step in range(sides + 1):
                angle = 2.0 * math.pi * step / sides
                normal = tuple(side[i] * math.cos(angle) + up[i] * math.sin(angle) for i in range(3))
                rings.append(tuple(point[i] + normal[i] * radius for i in range(3)))
                normals.append(normal)
                uvs.append((step / sides, index * 0.5))
        for index in range(len(points) - 1):
            for step in range(sides):
                a = index * (sides + 1) + step
                b = a + sides + 1
                indices += [a, b + 1, a + 1, a, b, b + 1]
        self.mesh(material, rings, normals, uvs, indices)


def sub(a, b):
    return tuple(x - y for x, y in zip(a, b, strict=True))


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def unit(a):
    length = math.sqrt(sum(x * x for x in a)) or 1.0
    return tuple(x / length for x in a)


@functools.cache
def lattice_value(x, z):
    return random.Random(x * 73856093 ^ z * 19349663).uniform(-1.0, 1.0)


def noise(x, z):
    """Smooth value noise in -1..1 with one lattice point per unit."""
    x0, z0 = math.floor(x), math.floor(z)
    fx, fz = x - x0, z - z0
    fx, fz = fx * fx * (3 - 2 * fx), fz * fz * (3 - 2 * fz)
    near = lattice_value(x0, z0) * (1 - fx) + lattice_value(x0 + 1, z0) * fx
    far = lattice_value(x0, z0 + 1) * (1 - fx) + lattice_value(x0 + 1, z0 + 1) * fx
    return near * (1 - fz) + far * fz


def worn_height(x, z, noise_at):
    """Worn asphalt: a shallow gutter along the middle and dents. `noise_at` is noise, or its version for arrays."""
    gutter = 0.018 * (abs(x) / HALF_ROAD_M) - 0.008
    return gutter + 0.016 * noise_at(x * 0.75 + 3.0, z * 0.6) + 0.004 * noise_at(x * 3.1, z * 3.1)


def road_height(x, z):
    """Level with the cross streets at both ends."""
    fade = min(1.0, (ALLEY_NEAR_Z - z) / 2.0, (z - ALLEY_FAR_Z) / 2.0)
    return max(fade, 0.0) * worn_height(x, z, noise)


def around_manhole(x, z):
    """The plate of the manhole cover lies lower than the road, so the road has a round hole there, whose edge is under
    the frame. Returns where to move a point of the road's grid, and how far down."""
    from_x, from_z = x - MANHOLE[0], z - MANHOLE[1]
    distance = math.hypot(from_x, from_z)
    if distance < 0.28:
        return x, z, 0.05
    if distance < 0.38:
        return MANHOLE[0] + from_x * 0.33 / distance, MANHOLE[1] + from_z * 0.33 / distance, 0.0
    return x, z, 0.0


def road():
    part = Part()
    step = 0.1
    columns = round(2 * HALF_ROAD_M / step)
    rows = round((ALLEY_NEAR_Z - ALLEY_FAR_Z) / step)
    positions, normals, uvs, indices = [], [], [], []
    for row in range(rows + 1):
        for column in range(columns + 1):
            x, z = -HALF_ROAD_M + column * step, ALLEY_FAR_Z + row * step
            x, z, hole = around_manhole(x, z)
            positions.append((x, road_height(x, z) - hole, z))
            slope_x = (road_height(x + 0.05, z) - road_height(x - 0.05, z)) / 0.1
            slope_z = (road_height(x, z + 0.05) - road_height(x, z - 0.05)) / 0.1
            normals.append(unit((-slope_x, 1.0, -slope_z)))
            uvs.append((x / ASPHALT_TILE_M, z / ASPHALT_TILE_M))
    for row in range(rows):
        for column in range(columns):
            a = row * (columns + 1) + column
            b = a + columns + 1
            indices += [a, b, b + 1, a, b + 1, a + 1]
    part.mesh("asphalt", positions, normals, uvs, indices)
    return part


def leaves():
    """Dead leaves the wind has left: most lie at the kerbs in loose groups, a few on the road and the pavement."""
    part = Part()
    generator = random.Random(31)
    groups = [(generator.choice((-1, 1)), generator.uniform(-11.0, 10.5)) for _ in range(6)]
    count = 0
    while count < 44:
        side, group_z = generator.choice(groups)
        z = group_z + generator.gauss(0.0, 0.35)
        x = side * (HALF_ROAD_M - 0.03 - abs(generator.gauss(0.0, 0.12)))
        if generator.random() < 0.25:
            x, z = generator.uniform(-2.7, 2.7), generator.uniform(-11.0, 10.5)
        on_pavement = abs(x) > HALF_ROAD_M
        ground = KERB_HEIGHT_M if on_pavement else road_height(x, z)
        if ground < WATER_Y + 0.002:
            continue
        leaf(part, (x, ground + 0.003, z), generator, count % 4)
        count += 1
    return part


def leaf(part, center, generator, picture):
    """A sheet of 2 by 4 quads that bends up along its middle and at its tip."""
    length, turn = generator.uniform(0.045, 0.085), generator.uniform(0.0, 2.0 * math.pi)
    fold, curl = generator.uniform(0.1, 0.45), generator.uniform(0.1, 0.6)
    width = length * 0.6
    positions, uvs = [], []
    for row in range(5):
        for column in range(3):
            across, along = (column - 1) * width / 2, (row / 4 - 0.5) * length
            lift = abs(across) * fold + curl * along * along / length * 2
            x = across * math.cos(turn) - along * math.sin(turn)
            z = across * math.sin(turn) + along * math.cos(turn)
            positions.append((center[0] + x, center[1] + lift, center[2] + z))
            uvs.append(((picture + 0.02 + 0.48 * column) / 4, row / 4))
    normals = [(0.0, 0.0, 0.0)] * len(positions)
    indices = []
    for row in range(4):
        for column in range(2):
            a = row * 3 + column
            for face in ((a, a + 3, a + 4), (a, a + 4, a + 1)):
                p, q, r = (positions[i] for i in face)
                normal = cross(sub(q, p), sub(r, p))
                for i in face:
                    normals[i] = tuple(normals[i][k] + normal[k] for k in range(3))
                indices += face
    part.mesh("dead_leaf", positions, [unit(normal) for normal in normals], uvs, indices)


def flat(part, material, low, high, y, tile_m):
    (x0, z0), (x1, z1) = low, high
    corners = ((x0, y, z1), (x1, y, z1), (x1, y, z0), (x0, y, z0))
    part.quad(material, corners, [(x / tile_m, z / tile_m) for x, _, z in corners])


def cross_streets():
    """The streets across the alley's ends. Their ground goes on under the walls, whose doors stand back."""
    part = Part()
    end = STREET_END_M
    kerb_x = end - 2.0
    kerb_top = KERB_HEIGHT_M + 0.004
    beside_x = HALF_ALLEY_M + 9.0
    for alley_z, kerb_z, away in ((ALLEY_FAR_Z, -21.0, -1), (ALLEY_NEAR_Z, 20.0, 1)):
        z0, z1 = sorted((alley_z, kerb_z))
        flat(part, "asphalt", (-kerb_x, z0), (kerb_x, z1), 0.0, ASPHALT_TILE_M)
        low, high = sorted((kerb_z, kerb_z + 2.6 * away))
        flat(part, "pavement", (-end, low), (end, high), KERB_HEIGHT_M, PAVEMENT_TILE_M)
        part.box("concrete", (-kerb_x, -0.05, kerb_z - 0.08), (kerb_x, kerb_top, kerb_z + 0.08), 0.6)
        low, high = sorted((alley_z, alley_z - 0.6 * away))
        for side in (-1, 1):
            x0, x1 = sorted((side * kerb_x, side * (end + 0.6)))
            flat(part, "pavement", (x0, z0), (x1, z1), KERB_HEIGHT_M, PAVEMENT_TILE_M)
            part.box("concrete", (side * kerb_x - 0.08, -0.05, z0), (side * kerb_x + 0.08, kerb_top, z1), 0.6)
            x0, x1 = sorted((side * beside_x, side * end))
            flat(part, "asphalt", (x0, low), (x1, high), 0.0, ASPHALT_TILE_M)
    return part


def sidewalks():
    part = Part()
    for side in (-1, 1):
        x0, x1 = sorted((side * HALF_ROAD_M, side * (HALF_ALLEY_M + 0.4)))
        flat(part, "pavement", (x0, ALLEY_FAR_Z), (x1, ALLEY_NEAR_Z), KERB_HEIGHT_M, PAVEMENT_TILE_M)
        kerb0, kerb1 = sorted((side * HALF_ROAD_M, side * (HALF_ROAD_M + 0.14)))
        z = ALLEY_FAR_Z
        while z < ALLEY_NEAR_Z - 0.01:
            part.box("concrete", (kerb0, -0.08, z + 0.006), (kerb1, KERB_HEIGHT_M + 0.006, z + 0.894), 0.6)
            z += 0.9
        # Across the ends, where the pavement meets the streets.
        end0, end1 = sorted((side * (HALF_ROAD_M + 0.146), side * HALF_ALLEY_M))
        for z in (ALLEY_FAR_Z, ALLEY_NEAR_Z - 0.14):
            part.box("concrete", (end0, -0.08, z), (end1, KERB_HEIGHT_M + 0.006, z + 0.14), 0.6)
    return part


def cables():
    part = Part()
    generator = random.Random(7)
    for z0, z1, y0, y1, radius in (
        (7.5, 6.2, 6.4, 6.9, 0.012),
        (6.9, 6.3, 6.7, 6.8, 0.009),
        (1.0, 2.6, 7.2, 6.1, 0.011),
        (-3.8, -3.1, 6.3, 6.6, 0.012),
        (-4.1, -3.2, 6.5, 6.7, 0.008),
        (-9.0, -10.2, 6.9, 6.2, 0.012),
    ):
        sag = generator.uniform(0.25, 0.6)
        points = []
        for step in range(25):
            t = step / 24
            points.append(
                (
                    -HALF_ALLEY_M + 2 * HALF_ALLEY_M * t,
                    y0 + (y1 - y0) * t - sag * 4 * t * (1 - t),
                    z0 + (z1 - z0) * t,
                )
            )
        part.tube("rubber", points, radius)
    for y, z_step, radius in ((3.42, 2.4, 0.014), (3.36, 3.1, 0.01)):  # Stapled along the right-hand wall.
        points = []
        for step in range(109):
            z = ALLEY_FAR_Z + step * 0.25
            points.append((HALF_ALLEY_M - 0.05, y - 0.05 * abs(math.sin(math.pi * z / z_step)), z))
        part.tube("rubber", points, radius)
    return part


def awning():
    """2.6 m wide, 1.1 m deep; its back edge is the entity's origin height, on the wall behind it."""
    part = Part()
    half, depth, drop = 1.3, 1.1, 0.55
    columns = 26
    for sheet in range(2):  # Upper side, then underside.
        positions, normals, uvs, indices = [], [], [], []
        for row in range(9):
            t = row / 8
            for column in range(columns + 1):
                x = -half + 2 * half * column / columns
                sag = 0.03 * math.sin(math.pi * t) * (1 + 0.6 * math.cos(6 * math.pi * column / columns))
                positions.append((x, -drop * t - sag - 0.004 * sheet, -depth * t))
                up = unit((0.0, depth, -drop))
                normals.append(up if sheet == 0 else tuple(-value for value in up))
                uvs.append((column / columns * 8, t))
        for row in range(8):
            for column in range(columns):
                a = row * (columns + 1) + column
                b = a + columns + 1
                quad = [a, a + 1, b + 1, a, b + 1, b]
                indices += quad if sheet == 0 else quad[::-1]
        part.mesh("awning_cloth", positions, normals, uvs, indices)
    front = -depth
    corners = ((half, -drop - 0.2, front), (-half, -drop - 0.2, front), (-half, -drop, front), (half, -drop, front))
    part.quad("awning_cloth", corners, ((8, 0.2), (0, 0.2), (0, 0), (8, 0)))
    part.quad("awning_cloth", corners[1::-1] + corners[:1:-1], ((0, 0.2), (8, 0.2), (8, 0), (0, 0)))
    for x in (-half + 0.03, half - 0.03):
        part.tube("steel", [(x, -0.03, 0.0), (x, -drop - 0.03, -depth + 0.02)], 0.014)
        part.tube("steel", [(x, -0.75, 0.0), (x, -drop - 0.04, -depth + 0.04)], 0.011)
    part.tube("steel", [(-half, -drop - 0.02, -depth + 0.02), (half, -drop - 0.02, -depth + 0.02)], 0.014)
    return part


def sign_board(face):
    """A blade sign on two brackets, 0.9 m tall; seen from both sides along the alley. The wall is at +Z."""
    part = Part()
    part.box("sign_case", (-0.06, 0.0, -0.72), (0.06, 0.9, -0.12), 1.0)
    for y in (0.15, 0.75):
        part.box("steel", (-0.015, y - 0.015, -0.12), (0.015, y + 0.015, 0.02), 1.0)
    for x in (-0.065, 0.065):
        side = 1 if x > 0 else -1
        z0, z1 = (-0.15, -0.69) if side > 0 else (-0.69, -0.15)
        part.quad(face, ((x, 0.03, z0), (x, 0.03, z1), (x, 0.87, z1), (x, 0.87, z0)), ((0, 1), (1, 1), (1, 0), (0, 0)))
    return part


def lamp_arm():
    """Wall plate and bent pipe that hold the street lamp 1.1 m off the wall behind the entity."""
    part = Part()
    part.box("steel", (-0.07, -0.16, -0.02), (0.07, 0.16, 0.02), 1.0)
    points = [(0.0, 0.0, 0.0), (0.0, 0.05, -0.2)]
    points += [(0.0, 0.05 + 0.25 * math.sin(t / 8 * math.pi / 2), -0.2 - 0.9 * t / 8) for t in range(1, 9)]
    part.tube("steel", points, 0.024, 12)
    return part


ROOM_DEPTH_M = 2.6
ROOM_HALF_WIDTH_M = 1.48
ROOM_HEIGHT_M = 2.75
# The four pictures in room.png: (column, row) of a 2 x 2 grid.
BACK_WALL, SIDE_WALL, FLOOR, CURTAIN = (0, 0), (1, 0), (0, 1), (1, 1)


def room_uv(tile, u, v):
    """A place in one picture of room.png, 0 to 1, kept off its edge so that the neighbor does not bleed in."""
    return tuple((tile[i] + 0.02 + 0.96 * value) / 2 for i, value in enumerate((u, v)))


def room(material, curtain_widths):
    """A furnished room behind a window that faces -Z. `curtain_widths` are how far, in meters, the curtains on the
    viewer's left and right are drawn."""
    part = Part()
    w, h, d = ROOM_HALF_WIDTH_M, ROOM_HEIGHT_M, ROOM_DEPTH_M

    def picture(tile, corners):
        part.quad(material, corners, [room_uv(tile, u, v) for u, v in ((0, 1), (1, 1), (1, 0), (0, 0))])

    picture(BACK_WALL, ((w, 0.0, d), (-w, 0.0, d), (-w, h, d), (w, h, d)))
    picture(SIDE_WALL, ((w, 0.0, 0.0), (w, 0.0, d), (w, h, d), (w, h, 0.0)))
    picture(SIDE_WALL, ((-w, 0.0, d), (-w, 0.0, 0.0), (-w, h, 0.0), (-w, h, d)))
    picture(FLOOR, ((w, 0.0, 0.0), (-w, 0.0, 0.0), (-w, 0.0, d), (w, 0.0, d)))
    picture(SIDE_WALL, ((w, h, d), (-w, h, d), (-w, h, 0.0), (w, h, 0.0)))

    for side, width in zip((1, -1), curtain_widths, strict=True):
        folds = max(2, round(width / 0.11))
        steps = folds * 6
        positions, normals, uvs, indices = [], [], [], []
        for step in range(steps + 1):
            along = step / steps
            x = side * w - side * width * along
            angle = 2.0 * math.pi * folds * along
            slope = -side * 0.035 * math.cos(angle) * 2.0 * math.pi * folds / width
            for y, v in ((0.05, 1.0), (h - 0.05, 0.0)):
                positions.append((x, y, 0.08 + 0.035 * math.sin(angle)))
                normals.append(unit((slope, 0.0, -1.0)))
                uvs.append(room_uv(CURTAIN, along, v))
        for step in range(steps):
            a, b = 2 * step, 2 * step + 2
            corners = (a, b, b + 1, a + 1) if side > 0 else (b, a, a + 1, b + 1)
            indices += [corners[i] for i in (0, 1, 2, 0, 2, 3)]
        part.mesh(material, positions, normals, uvs, indices)
    return part


ROOM_CURTAINS = {"open": (0.55, 0.45), "half": (1.15, 0.35)}


# What pure white in the sign's texture gives off. Internally lit signs measured at night: white 75 to 700 nits, red 8
# to 100 (United States Sign Council Foundation, "Sign Lighting Impact on the Environment", 2018, appendix A).
SIGN_NITS = 85.0
# A white wall in a room lit to 100 lux: 100 / pi. Measured living rooms: 3 to 410 lux, median 23 at the eye
# (Miller and Kinzey, "Home Nighttime Light Exposures", LD+A, July 2018). Divided by the luminance of each lamp color.
ROOM_NITS = 31.8

PARTS = {
    "road": road,
    "cross_streets": cross_streets,
    "sidewalks": sidewalks,
    "cables": cables,
    "awning": awning,
    "sign_board": lambda: sign_board("sign_face"),
    "sign_board_lit": lambda: sign_board("sign_face_lit"),
    "lamp_arm": lamp_arm,
    **{
        f"{light}_{name}": functools.partial(room, light, widths)
        for light in ("room_dark", "room_warm", "room_cool")
        for name, widths in ROOM_CURTAINS.items()
    },
    "leaves": leaves,
}
PART_NAMES = tuple(PARTS)


def draw_room(path):
    """What the surfaces of a room behind a window look like, each with the light a room has at that place."""
    from PIL import Image, ImageDraw, ImageFilter  # noqa: PLC0415  (only this step needs Pillow)

    size = 512

    def shaded(color, brightness):
        """`brightness(x, y)` takes 0 to 1 from the left and from the top."""
        picture = Image.new("RGB", (size, size))
        picture.putdata(
            [
                tuple(round(channel * brightness(x / size, y / size)) for channel in color)
                for y in range(size)
                for x in range(size)
            ]
        )
        return picture

    def lamp(x, y):
        return 0.3 + 0.7 * math.exp(-(((x - 0.6) / 0.42) ** 2) - ((y - 0.28) / 0.45) ** 2)

    generator = random.Random(3)
    back = shaded((225, 208, 182), lamp)
    draw = ImageDraw.Draw(back)
    draw.rectangle((70, 130, 170, 260), fill=(58, 46, 38))  # A framed picture.
    draw.rectangle((78, 138, 162, 252), fill=(116, 128, 122))
    draw.polygon(((78, 252), (118, 180), (162, 252)), fill=(70, 88, 74))
    draw.rectangle((330, 120, 480, 500), fill=(66, 48, 36))  # A bookcase.
    for shelf in range(4):
        bottom = 200 + shelf * 92
        draw.rectangle((338, bottom - 78, 472, bottom), fill=(38, 28, 22))
        x = 342
        while x < 462:
            width = generator.randint(6, 13)
            color = generator.choice(((112, 60, 46), (60, 72, 98), (134, 116, 84), (48, 74, 56), (150, 140, 124)))
            draw.rectangle((x, bottom - generator.randint(44, 68), x + width, bottom), fill=color)
            x += width + 1
    draw.rounded_rectangle((30, 330, 300, 500), 22, fill=(84, 70, 68))  # A sofa.
    draw.rounded_rectangle((44, 400, 286, 470), 14, fill=(98, 82, 78))
    draw.rectangle((0, 498, size, size), fill=(150, 138, 120))
    back = back.filter(ImageFilter.GaussianBlur(0.8))

    side = shaded((222, 206, 182), lambda x, y: 0.42 + 0.3 * math.sin(math.pi * x) * (1.0 - 0.5 * y))
    floor = shaded((112, 78, 52), lambda x, y: (0.6 + 0.3 * (1.0 - y)) * (0.9 + 0.1 * math.sin(int(x * 14) * 2.4)))
    draw = ImageDraw.Draw(floor)
    draw.rectangle((110, 120, 410, 380), fill=(96, 62, 56))  # A rug.
    draw.rectangle((124, 134, 396, 366), outline=(150, 128, 100), width=6)
    curtain = shaded((206, 192, 168), lambda x, y: 0.86 + 0.1 * math.sin(x * 60.0) - 0.12 * y)

    atlas = Image.new("RGB", (2 * size, 2 * size))
    for picture, tile in ((back, BACK_WALL), (side, SIDE_WALL), (floor, FLOOR), (curtain, CURTAIN)):
        atlas.paste(picture, (tile[0] * size, tile[1] * size))
    atlas.save(path)


def draw_leaves(path):
    """Four dead leaves side by side, tip up, cut out by their alpha."""
    from PIL import Image, ImageDraw  # noqa: PLC0415

    size = 256
    image = Image.new("RGBA", (4 * size, size))
    draw = ImageDraw.Draw(image)
    colors = ((104, 72, 38), (122, 92, 48), (84, 58, 36), (112, 78, 34))
    for picture, color in enumerate(colors):
        middle = (picture + 0.5) * size
        image.paste((*color, 0), (picture * size, 0, (picture + 1) * size, size))
        rim = []
        for step in range(41):
            t = step / 40
            teeth = 1.0 + 0.05 * math.sin(step * 2.6 + picture)
            rim.append((size * 0.44 * math.sin(math.pi * t**0.8) ** 0.9 * teeth, size * (0.03 + 0.85 * t)))
        outline = [(middle + half, y) for half, y in rim] + [(middle - half, y) for half, y in reversed(rim)]
        draw.polygon(outline, fill=(*color, 255))
        vein = (*(round(channel * 0.68) for channel in color), 255)
        draw.line((middle, size * 0.06, middle, size * 0.99), fill=vein, width=6)
        for step in range(1, 7):
            y = size * (0.12 + 0.11 * step)
            reach = size * 0.34 * math.sin(math.pi * min(1.0, 0.12 + 0.13 * step))
            for side in (-1, 1):
                draw.line((middle, y, middle + side * reach, y - size * 0.1), fill=vein, width=3)
    image.save(path)


def draw_sign(path):
    from PIL import Image, ImageDraw  # noqa: PLC0415

    image = Image.new("RGB", (256, 384), (225, 60, 95))
    draw = ImageDraw.Draw(image)
    draw.rounded_rectangle((14, 14, 241, 369), 20, outline=(255, 235, 225), width=8)
    draw.rounded_rectangle((70, 150, 170, 270), 14, fill=(255, 240, 225))  # A coffee cup.
    draw.ellipse((150, 170, 205, 235), outline=(255, 240, 225), width=12)
    draw.rounded_rectangle((55, 286, 190, 298), 6, fill=(255, 240, 225))
    for x in (90, 120, 150):
        draw.line([(x + 8 * math.sin(y / 9), y) for y in range(80, 138, 2)], fill=(255, 240, 225), width=7)
    image.save(path)


def draw_awning(path):
    from PIL import Image, ImageDraw  # noqa: PLC0415

    image = Image.new("RGB", (256, 256), (176, 164, 140))
    ImageDraw.Draw(image).rectangle((0, 0, 127, 255), fill=(38, 74, 62))
    pixels = image.load()
    generator = random.Random(5)
    for y in range(256):
        for x in range(256):
            stain = 0.86 + 0.1 * noise(x / 40, y / 23) + generator.uniform(-0.04, 0.04)
            pixels[x, y] = tuple(min(255, round(channel * stain)) for channel in pixels[x, y])
    image.save(path)


def plain(color, roughness, metallic=0.0):
    return {
        "pbrMetallicRoughness": {
            "baseColorFactor": [*color, 1.0],
            "metallicFactor": metallic,
            "roughnessFactor": roughness,
        }
    }


def write_kit(directory, texture_sets):
    """texture_sets maps "asphalt", "pavement" and "concrete" to the file names of their three maps."""
    draw_room(directory / "room.png")
    draw_sign(directory / "sign.png")
    draw_awning(directory / "awning.png")
    draw_leaves(directory / "leaves.png")
    images, materials = [], {}

    def texture(uri):
        if uri not in images:
            images.append(uri)
        return {"index": images.index(uri)}

    def textured(uri, tint, roughness, emissive=None):
        material = plain(tint, roughness)
        material["pbrMetallicRoughness"]["baseColorTexture"] = texture(uri)
        if emissive:
            material["emissiveTexture"] = texture(uri)
            material["emissiveFactor"] = list(emissive[0])
            material["extensions"] = {"KHR_materials_emissive_strength": {"emissiveStrength": emissive[1]}}
        return material

    for name, (base_color, normal, orm) in texture_sets.items():
        materials[name] = {
            "pbrMetallicRoughness": {
                "baseColorTexture": texture(base_color),
                "metallicRoughnessTexture": texture(orm),
            },
            "normalTexture": texture(normal),
            "occlusionTexture": texture(orm),
        }
    materials["rubber"] = plain((0.015, 0.015, 0.016), 0.55)
    materials["steel"] = plain((0.09, 0.09, 0.1), 0.45, 1.0)
    materials["sign_case"] = plain((0.03, 0.03, 0.035), 0.4)
    materials["sign_face"] = textured("sign.png", (0.8, 0.8, 0.8), 0.3)
    materials["sign_face_lit"] = textured("sign.png", (0.8, 0.8, 0.8), 0.3, ((1.0, 1.0, 1.0), SIGN_NITS))
    materials["awning_cloth"] = textured("awning.png", (1.0, 1.0, 1.0), 0.9)
    materials["room_dark"] = textured("room.png", (0.12, 0.12, 0.12), 0.9)
    materials["room_warm"] = textured("room.png", (0.35, 0.35, 0.35), 0.9, ((1.0, 0.72, 0.42), ROOM_NITS / 0.758))
    materials["room_cool"] = textured("room.png", (0.35, 0.35, 0.35), 0.9, ((0.75, 0.9, 1.0), ROOM_NITS / 0.875))

    materials["dead_leaf"] = textured("leaves.png", (1.0, 1.0, 1.0), 0.75)
    materials["dead_leaf"].update({"alphaMode": "MASK", "alphaCutoff": 0.5, "doubleSided": True})

    names = list(materials)
    data = bytearray()
    views, accessors, meshes, nodes = [], [], [], []

    def accessor(values, layout, component, kind, bounds=False):
        view = {"buffer": 0, "byteOffset": len(data), "byteLength": len(values) * struct.calcsize(layout)}
        for value in values:
            data.extend(struct.pack(layout, *value))
        views.append(view)
        entry = {"bufferView": len(views) - 1, "componentType": component, "count": len(values), "type": kind}
        if bounds:
            entry["min"] = [min(value[i] for value in values) for i in range(3)]
            entry["max"] = [max(value[i] for value in values) for i in range(3)]
        accessors.append(entry)
        return len(accessors) - 1

    for name, build in PARTS.items():
        primitives = []
        for material, (positions, normals, uvs, indices) in build().primitives.items():
            attributes = {
                "POSITION": accessor([(-x, y, -z) for x, y, z in positions], "<3f", 5126, "VEC3", bounds=True),
                "NORMAL": accessor([(-x, y, -z) for x, y, z in normals], "<3f", 5126, "VEC3"),
                "TEXCOORD_0": accessor(uvs, "<2f", 5126, "VEC2"),
            }
            primitives.append(
                {
                    "attributes": attributes,
                    "indices": accessor([(index,) for index in indices], "<I", 5125, "SCALAR"),
                    "material": names.index(material),
                }
            )
        nodes.append({"name": name, "mesh": len(meshes)})
        meshes.append({"name": name, "primitives": primitives})

    (directory / "city_alley_kit.bin").write_bytes(data)
    gltf = {
        "asset": {"version": "2.0", "generator": "city_alley_kit.py"},
        "extensionsUsed": ["KHR_materials_emissive_strength"],
        "scene": 0,
        "scenes": [{"nodes": list(range(len(nodes)))}],
        "nodes": nodes,
        "meshes": meshes,
        "materials": [{"name": name, **materials[name]} for name in names],
        "textures": [{"source": index, "sampler": 0} for index in range(len(images))],
        "samplers": [{"wrapS": 10497, "wrapT": 10497}],
        "images": [{"uri": uri} for uri in images],
        "accessors": accessors,
        "bufferViews": views,
        "buffers": [{"uri": "city_alley_kit.bin", "byteLength": len(data)}],
    }
    path = directory / "city_alley_kit.gltf"
    path.write_text(json.dumps(gltf, indent=1) + "\n", encoding="utf-8", newline="\n")
    return path
