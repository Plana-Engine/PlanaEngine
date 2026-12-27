"""Pictures for bake_surface_aging.py: from a height map, where wear starts, rusty water runs and dirt gathers."""

import io

import numpy as np
from PIL import Image

SEED = 5
LOWEST_MM = -400.0
# The texture stores the wear order bent like this, because the first spots to wear matter most.
ORDER_BEND = 0.31
RUSTS = ("painted", "iron")
# Bare metal has no paint to hold the rust back.
BARE_METAL_BEND = 0.45
# Models that stand side by side at this distance continue each other's damp foot.
FOOT_PERIOD_MM = 4000.0


def clamp01(values):
    return np.clip(values, 0.0, 1.0)


class Canvas:
    """Works in millimetres on pictures of one size."""

    def __init__(self, shape, mm_per_texel):
        self.shape = shape
        self.mm_per_texel = mm_per_texel
        self.random = np.random.default_rng(SEED)

    def blur(self, picture, down_mm, across_mm=None):
        """Gaussian; the border texels go on outside."""
        across_mm = down_mm if across_mm is None else across_mm
        sigmas = (down_mm / self.mm_per_texel, across_mm / self.mm_per_texel)
        margins = [min(int(3 * sigma) + 1, size) for sigma, size in zip(sigmas, self.shape, strict=True)]
        padded = np.pad(picture, [(margin, margin) for margin in margins], mode="edge")
        frequency_v = np.fft.fftfreq(padded.shape[0])[:, None] * sigmas[0]
        frequency_u = np.fft.rfftfreq(padded.shape[1])[None, :] * sigmas[1]
        response = np.exp(-2.0 * np.pi**2 * (frequency_v**2 + frequency_u**2))
        blurred = np.fft.irfft2(np.fft.rfft2(padded) * response, s=padded.shape)
        return blurred[margins[0] : -margins[0], margins[1] : -margins[1]]

    def noise(self, shortest_mm, longest_mm, falloff=1.6, stretch_down=1.0):
        """0 to 1, evenly spread. A higher falloff gives calmer noise."""
        frequency_v = np.fft.fftfreq(self.shape[0])[:, None] / self.mm_per_texel * stretch_down
        frequency_u = np.fft.rfftfreq(self.shape[1])[None, :] / self.mm_per_texel
        frequency = np.hypot(frequency_v, frequency_u)
        frequency[0, 0] = 1.0
        amplitude = frequency**-falloff * (frequency > 1.0 / longest_mm) * (frequency < 1.0 / shortest_mm)
        phase = np.exp(2j * np.pi * self.random.random(amplitude.shape))
        return ranked(np.fft.irfft2(amplitude * phase, s=self.shape))

    def shifted_down(self, picture, distance_mm):
        rows = max(round(abs(distance_mm) / self.mm_per_texel), 1)
        if distance_mm > 0:
            return np.pad(picture, ((rows, 0), (0, 0)), mode="edge")[:-rows]
        return np.pad(picture, ((0, rows), (0, 0)), mode="edge")[rows:]

    def distance_from(self, things):
        """Millimetres to the nearest texel that is set, along rows, columns and diagonals."""
        steps = np.where(things, 0.0, 1e6)
        for rows in (range(1, self.shape[0]), range(self.shape[0] - 2, -1, -1)):
            for row in rows:
                before = steps[row - rows.step]
                beside = np.minimum(np.roll(before, 1), np.roll(before, -1)) + 1.41
                steps[row] = np.minimum(steps[row], np.minimum(before + 1.0, beside))
        for columns in (range(1, self.shape[1]), range(self.shape[1] - 2, -1, -1)):
            for column in columns:
                steps[:, column] = np.minimum(steps[:, column], steps[:, column - columns.step] + 1.0)
        return steps * self.mm_per_texel

    def run_off(self, source, heights_mm, lanes, reach_mm, wander):
        """What flows down from the source; every step back under an edge drops most of it."""
        flowed = np.zeros(self.shape)
        kept = np.exp(-self.mm_per_texel / reach_mm)
        carried = np.zeros(self.shape[1])
        previous = heights_mm[0]
        for row in range(self.shape[0]):
            spread = 0.5 * (np.roll(carried, 1) + np.roll(carried, -1))
            carried = carried * (1.0 - wander) + spread * wander
            carried = carried * kept * np.where(heights_mm[row] - previous < -2.5, 0.35, 1.0)
            carried = carried + source[row] * lanes[row] * 0.02 * self.mm_per_texel
            flowed[row] = carried
            previous = heights_mm[row]
        return flowed


def damp_foot(canvas, right_mm, heights_mm, is_wall, up_mm, middle, fine):
    """The damp, mossy band where things stand on the ground, 0 to 1. Its reach depends on the place along the wall
    only, so that it goes on from the wall and the things before it to the floor."""
    random = np.random.default_rng(SEED + 1)
    wave = sum(
        np.sin(2.0 * np.pi * (turns * right_mm / FOOT_PERIOD_MM + random.random())) / turns**0.6
        for turns in range(1, 14)
    )
    reach = 50.0 + 330.0 * clamp01(0.5 + 0.28 * wave) ** 1.6
    ragged = 0.45 + 0.6 * middle + 0.3 * fine
    distance = np.maximum(up_mm, 0.0) if is_wall else canvas.distance_from(heights_mm > 40.0)
    left = 1.0 - distance / (reach * ragged * (1.0 if is_wall else 1.3))
    return clamp01(left) * (0.6 + 0.4 * fine)


def cracks(canvas, seam):
    """Hairlines that cross a floor, fork and end at a joint; 1 in the middle of a line."""
    drawn = np.zeros(canvas.shape)
    size = np.array(canvas.shape) * canvas.mm_per_texel
    random = canvas.random
    ends = [(random.random(2) * size, 2.0 * np.pi * random.random(), 1.0) for _ in range(round(size.prod() / 1.1e6))]
    while ends:
        place, heading, strength = ends.pop()
        bend = 0.0
        length = int(random.uniform(150, 450) * strength)
        for step in range(length):
            row, column = (place / canvas.mm_per_texel).astype(int)
            if not (1 <= row < canvas.shape[0] - 1 and 1 <= column < canvas.shape[1] - 1):
                break
            if step > 12 and seam[row, column] > 0.6:
                break
            fading = strength * min(1.0, 2.5 * (1.0 - step / length)) * random.uniform(0.7, 1.0)
            drawn[row, column] = max(drawn[row, column], fading)
            # It swings around its heading, with a kink now and then.
            bend = 0.94 * bend + random.normal(0.0, 0.16) + (random.normal(0.0, 0.8) if random.random() < 0.06 else 0.0)
            course = heading + bend
            place = place + canvas.mm_per_texel * 0.9 * np.array([np.sin(course), np.cos(course)])
            if strength > 0.4 and random.random() < 0.01:
                ends.append((place, heading + random.choice([-1.0, 1.0]) * random.uniform(0.5, 1.2), 0.62 * strength))
    return clamp01(np.maximum(drawn, 1.9 * canvas.blur(drawn, 0.6 * canvas.mm_per_texel)))


def ranked(values):
    """Each value's rank, 0 to 1."""
    ranks = np.empty(values.size, np.float32)
    ranks[np.argsort(values, axis=None, kind="stable")] = np.linspace(0.0, 1.0, values.size, dtype=np.float32)
    return ranks.reshape(values.shape)


def aging_channels(chart, heights, owners, materials, metres_per_texel):
    """Red: wear order, green: rusty run-off on walls and cracks in floors, blue: dirt and, over 0.5, the damp foot."""
    canvas = Canvas(heights.shape, metres_per_texel * 1000.0)
    heights_mm = np.where(np.isfinite(heights), heights * 1000.0, LOWEST_MM)
    is_wall = chart["view"] == "front"
    up_mm = np.linspace(chart["up"][1], chart["up"][0], heights.shape[0])[:, None] * 1000.0
    right_mm = np.linspace(chart["right"][0], chart["right"][1], heights.shape[1])[None, :] * 1000.0

    fine = canvas.noise(2.5 * canvas.mm_per_texel, 200.0, falloff=1.1)
    middle = canvas.noise(2.5 * canvas.mm_per_texel, 600.0, falloff=1.7)
    broad = canvas.noise(150.0, 1400.0)
    lanes = canvas.noise(2.5 * canvas.mm_per_texel, 400.0, falloff=1.2, stretch_down=14.0)
    ground = np.exp(-np.maximum(up_mm, 0.0) / 260.0) if is_wall else np.zeros_like(up_mm)

    convex = clamp01((heights_mm - canvas.blur(heights_mm, 6.0)) / 1.5)
    seam = clamp01((canvas.blur(heights_mm, 5.0) - heights_mm) / 2.5)
    stands_out_below = clamp01((canvas.shifted_down(heights_mm, -9.0) - heights_mm) / 6.0) if is_wall else seam
    ledge = canvas.blur(stands_out_below, 5.0, 3.0)

    split = np.zeros(canvas.shape) if is_wall else cracks(canvas, seam)
    ledge = np.maximum(ledge, clamp01(2.5 * canvas.blur(split, 14.0)))
    order = wear_order(canvas, owners, materials, convex, seam, ledge, ground, fine, middle, broad)

    material_of = np.array([*materials, None], dtype=object)[owners]
    rusts = np.isin(material_of, RUSTS)
    bare = clamp01((order - 0.81) / 0.02) * rusts
    stain = np.zeros(canvas.shape)
    if is_wall:
        flowed = canvas.run_off(bare * (0.4 + 0.6 * fine), heights_mm, 0.25 + 1.5 * lanes, 420.0, 0.35)
        stain = 1.0 - np.exp(-1.6 * flowed)
    stain = np.maximum(stain, 0.8 * canvas.blur(bare, 7.0)) * (0.45 + 0.75 * lanes)
    stain = np.where(material_of == "mineral", np.maximum(stain * is_wall, split), stain)

    dirt = dirt_amount(canvas, heights_mm, is_wall, ground, ledge, fine, middle, broad, lanes)
    if is_wall:
        # Soot gets into the pores of brick and stone everywhere.
        dirt = dirt + np.select(
            [material_of == "mineral", material_of == "plaster"],
            [0.12 + 0.4 * broad * (0.4 + 0.7 * middle) + 0.1 * fine, 0.3 * broad * middle + 0.05 * fine],
            0.0,
        )
    if chart["handle"] is not None:
        dirt = rub_with_hands(dirt, (right_mm, up_mm), chart["handle"], fine, middle)
    foot = damp_foot(canvas, right_mm, heights_mm, is_wall, up_mm, middle, fine)
    # The upper half of the channel is the damp foot alone, the lower half all other dirt.
    soiled = np.maximum(0.5 * (1.0 - np.exp(-1.25 * dirt)), np.where(foot > 0.02, 0.5 + 0.5 * foot, 0.0))
    return clamp01(np.stack([1.0 - (1.0 - order) ** ORDER_BEND, stain, soiled], axis=-1))


def wear_order(canvas, owners, materials, convex, seam, ledge, ground, fine, middle, broad):
    """1 where a material fails first. Ranked for each material, so an amount of wear bares the same share of each."""
    zones = ranked(0.55 * broad + 0.45 * middle + 0.6 * ground)
    knocked = canvas.blur(convex, 3.0)
    damp = 0.85 * ledge + 0.45 * canvas.blur(seam, 5.0) + 0.55 * ground * (0.4 + 0.6 * middle)
    flakes = canvas.noise(2.1 * canvas.mm_per_texel, 600.0, falloff=1.15)
    order = np.zeros(canvas.shape)
    for material in {name for name in materials if name is not None}:
        members = [number for number, name in enumerate(materials) if name == material]
        here = np.isin(owners, members)
        if not here.any():
            continue
        if material == "plaster":
            # It holds together: whole sheets come off, from corners and from the damp foot of the wall.
            corners = clamp01(2.5 * canvas.blur(np.maximum(ledge, convex), 70.0))
            sheets = canvas.noise(90.0, 1500.0, falloff=2.2)
            pieces = canvas.noise(4.0 * canvas.mm_per_texel, 260.0, falloff=1.9)
            fails = sheets + 0.35 * corners * sheets + 0.3 * ground + 0.2 * pieces
            order[here] = ranked(fails[here])
            continue
        if material == "wood":
            weak = 0.5 * knocked + 0.7 * damp
        elif material == "mineral":
            weak = 1.4 * knocked + 0.5 * damp
        else:
            weak = 0.8 * knocked + damp + 0.4 * seam
        # Edges fail in places, not as an outline: the flakes decide where along them.
        weak = np.minimum(weak, 1.0) * (0.25 + 0.75 * clamp01((0.6 * flakes + 0.5 * zones - 0.3) / 0.4))
        fails = 0.75 * weak + flakes * (0.6 + 0.5 * zones) + 0.35 * zones**2 + 0.12 * fine
        order[here] = ranked(fails[here]) ** (BARE_METAL_BEND if material in ("steel", "iron") else 1.0)
    return order


def dirt_amount(canvas, heights_mm, is_wall, ground, ledge, fine, middle, broad, lanes):
    """Soot where rain does not reach, dust on ledges, water marks below them, splashes above the ground."""
    corner = clamp01((canvas.blur(heights_mm, 16.0) - heights_mm) / 5.0)
    recess = clamp01((canvas.blur(heights_mm, 60.0) - heights_mm) / 12.0)
    patches = clamp01((0.55 * broad + 0.75 * middle - 0.4) / 0.5)
    hollow = (0.75 * corner + 0.45 * recess) * (0.2 + 1.2 * patches) * (0.6 + 0.6 * fine)
    if not is_wall:
        wall_foot = clamp01(canvas.blur(np.maximum(heights_mm, 0.0), 160.0) / 60.0)
        trodden = 0.2 + 0.32 * broad * (0.3 + 0.9 * middle) + 0.16 * fine
        return 1.2 * hollow + 0.8 * wall_foot * (0.3 + 0.9 * middle) + trodden
    step_back = clamp01((canvas.shifted_down(heights_mm, 10.0) - heights_mm) / 6.0)
    marks = canvas.run_off(step_back * (middle > 0.35), heights_mm, 0.25 + 1.5 * lanes, 650.0, 0.22)
    marks = (1.0 - np.exp(-1.3 * marks)) * (0.35 + 0.5 * lanes)
    sheltered = canvas.shifted_down(canvas.blur(step_back, 45.0, 90.0), 40.0)
    splashes = clamp01((fine - 1.0 + 0.5 * ground) / 0.08) + ground * (0.35 + 0.8 * middle) * (0.5 + 0.7 * broad)
    veil = 0.42 * clamp01(0.55 * broad + 0.35 * middle + 0.2 * lanes - 0.13) * (0.55 + 0.45 * fine)
    soot = 1.1 * sheltered * (0.25 + 0.9 * middle)
    return (
        0.8 * hollow
        + 0.75 * ledge * (0.15 + 0.95 * middle) * (0.4 + 0.6 * fine)
        + 1.25 * marks
        + 1.1 * splashes
        + veil
        + soot
    )


def rub_with_hands(dirt, position_mm, handle, fine, middle):
    """Hands keep the place around a handle clean and leave a greasy ring around it."""
    right_mm = position_mm[0] - handle[0] * 1000.0
    up_mm = position_mm[1] - handle[1] * 1000.0
    rubbed = np.exp(-(((right_mm / 190.0) ** 2 + (up_mm / 260.0) ** 2) ** 1.4))
    ring = np.exp(-(((right_mm / 150.0) ** 2 + (up_mm / 330.0) ** 2 - 1.0) ** 2) / 0.35)
    return dirt * (1.0 - 0.75 * rubbed * (0.6 + 0.4 * middle)) + 0.3 * ring * (0.3 + 0.7 * middle) * (0.5 + 0.5 * fine)


def write_texture(path, images):
    """Stacks the charts. The cooker reads a color texture as sRGB. Returns the size of the file in bytes."""
    linear = np.concatenate(images, axis=0)
    encoded = np.where(linear <= 0.0031308, linear * 12.92, 1.055 * np.maximum(linear, 1e-9) ** (1.0 / 2.4) - 0.055)
    stream = io.BytesIO()
    Image.fromarray((encoded * 255.0 + 0.5).astype(np.uint8), "RGB").save(stream, "PNG", optimize=True)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(stream.getvalue())
    return len(stream.getvalue())
