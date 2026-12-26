"""Images of the material library (material_library.py): the packed maps of a scan and the noise of its layers."""

import io

import numpy as np
from format_json import write_canonical
from PIL import Image

NOISE_SIZE = 512
NOISE_SEED = 20


def tileable_noise(random_source, falloff, stretch=(1.0, 1.0), lowest_frequency=1.0):
    """Spectral noise that repeats seamlessly; no wave is longer than 1 / lowest_frequency of the image."""
    frequency_v = np.fft.fftfreq(NOISE_SIZE)[:, None] * NOISE_SIZE * stretch[1]
    frequency_u = np.fft.rfftfreq(NOISE_SIZE)[None, :] * NOISE_SIZE * stretch[0]
    radius = np.hypot(frequency_u, frequency_v)
    radius[0, 0] = 1.0
    amplitude = radius**-falloff
    amplitude[radius < lowest_frequency] = 0.0
    amplitude[0, 0] = 0.0
    phase = np.exp(2j * np.pi * random_source.random(amplitude.shape))
    return np.fft.irfft2(amplitude * phase, s=(NOISE_SIZE, NOISE_SIZE))


def evenly_spread(values):
    """Each value's rank, 0 to 1."""
    ranks = np.empty(values.size)
    ranks[np.argsort(values, axis=None, kind="stable")] = np.linspace(0.0, 1.0, values.size)
    return ranks.reshape(values.shape)


def spot_field(random_source):
    """How near the closest of some scattered points is."""
    points = random_source.random((220, 2)) * NOISE_SIZE
    grid = np.stack(np.meshgrid(np.arange(NOISE_SIZE), np.arange(NOISE_SIZE)), axis=-1)
    nearest = np.full((NOISE_SIZE, NOISE_SIZE), np.inf)
    for point in points:
        offset = np.abs(grid - point)
        offset = np.minimum(offset, NOISE_SIZE - offset)
        nearest = np.minimum(nearest, np.hypot(offset[..., 0], offset[..., 1]) * (0.6 + 0.8 * random_source.random()))
    return -nearest


def write_layer_noise(path):
    random_source = np.random.default_rng(NOISE_SEED)
    channels = [
        evenly_spread(tileable_noise(random_source, 1.9)),
        evenly_spread(tileable_noise(random_source, 1.15)),
        evenly_spread(spot_field(random_source)),
        evenly_spread(tileable_noise(random_source, 1.35, stretch=(1.0, 7.0), lowest_frequency=5.0)),
    ]
    path.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray((np.stack(channels, axis=-1) * 255.0 + 0.5).astype(np.uint8), "RGBA").save(path)
    write_canonical(path.with_name(f"{path.name}.cook.json"), {"unrelated_channels": True})


def shrunk(image, texture_size):
    if image.width <= texture_size:
        return image
    return image.resize((texture_size, texture_size * image.height // image.width), Image.Resampling.LANCZOS)


def spread_pieces(color, height, piece_px, strength):
    """Sets bricks further apart in color: each one's difference from the average grows by `strength`. The joints
    between them are low and stay as they are. Also gives how much darker each became, 0 for the average."""
    values = np.asarray(color, dtype=np.float32) / 255.0 + 1e-3
    levels = np.asarray(height.convert("L").resize(color.size), dtype=np.float32) / 255.0
    saturation = 1.0 - values.min(axis=-1) / values.max(axis=-1)
    is_piece = np.clip((saturation - 0.3) / 0.15, 0.0, 1.0) * np.clip(
        (levels - np.percentile(levels, 12)) * 12.0, 0.0, 1.0
    )
    weights = wrapped_blur(is_piece, piece_px) + 1e-4
    logarithm = np.log(values)
    pieces = np.stack([wrapped_blur(logarithm[..., c] * is_piece, piece_px) / weights for c in range(3)], axis=-1)
    average = (logarithm * is_piece[..., None]).sum(axis=(0, 1)) / is_piece.sum()
    change = (pieces - average) * is_piece[..., None] * strength
    spread = np.exp(np.minimum(logarithm + change, 0.0))
    return Image.fromarray((spread * 255.0).astype(np.uint8)), -change.mean(axis=-1)


def paint_over_yellow(image, paint):
    """Gives the yellow paint of a rusty scan another color and leaves its rust: next to red, paint keeps far more green
    than rust does. The scan's own light and dark stay in the new color."""
    values = (np.asarray(image, dtype=np.float32) / 255.0) ** 2.2
    is_paint = np.clip((values[..., 1] / np.maximum(values[..., 0], 1e-3) - 0.25) / 0.18, 0.0, 1.0)[..., None]
    luminance = values @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)
    shade = np.clip(luminance / np.percentile(luminance[is_paint[..., 0] > 0.9], 60), 0.35, 1.5)[..., None]
    painted = np.array(paint) * shade * is_paint + values * (1.0 - is_paint)
    return Image.fromarray((np.clip(painted, 0.0, 1.0) ** (1.0 / 2.2) * 255.0).astype(np.uint8))


def wrapped_blur(picture, sigma_px):
    response = [np.exp(-2.0 * (np.pi * sigma_px * np.fft.fftfreq(size)) ** 2) for size in picture.shape]
    return np.fft.irfft2(
        np.fft.rfft2(picture) * np.outer(response[0], response[1][: picture.shape[1] // 2 + 1]), s=picture.shape
    )


def pack_maps(sources, gain, is_dyed, texture_size, piece_spread=0.0, paint=None):
    """(media type, bytes) of the color with height, the normal and the occlusion-roughness-metallic map of a scan, from
    its color, normal, "arm" and height files. No map is wider than texture_size."""
    color, normal, arm, height = sources
    image = shrunk(Image.open(color).convert("RGB"), texture_size)
    darkened = None
    if piece_spread > 0.0:
        image, darkened = spread_pieces(image, Image.open(height), image.width / 146.0, piece_spread)
    if is_dyed:
        grey = np.asarray(image.convert("L"), dtype=np.float32)
        image = Image.fromarray(np.clip(grey * (225.0 / grey.mean()), 0, 255).astype(np.uint8)).convert("RGB")
    image = image.point(
        [min(255, round(value * channel_gain ** (1 / 2.2))) for channel_gain in gain for value in range(256)]
    )
    if paint is not None:
        image = paint_over_yellow(image, paint)
    levels = np.asarray(Image.open(height).convert("L").resize(image.size), dtype=np.float32)
    low, high = np.percentile(levels, (1, 99))
    image.putalpha(Image.fromarray((np.clip((levels - low) / max(high - low, 1.0), 0, 1) * 255).astype(np.uint8)))
    color_height = io.BytesIO()
    image.save(color_height, "PNG", compress_level=6)
    # Occlusion and roughness change slowly, so half the resolution looks the same.
    surface = shrunk(Image.open(arm).convert("RGB"), texture_size)
    if darkened is not None:
        # A brick that burnt darker is glassier.
        occlusion, roughness, metallic = surface.split()
        smoother = 1.0 - np.clip(1.4 * darkened, -0.1, 0.45)
        roughness = np.clip(np.asarray(roughness, dtype=np.float32) * smoother, 0, 255).astype(np.uint8)
        surface = Image.merge("RGB", (occlusion, Image.fromarray(roughness), metallic))
    packed = io.BytesIO()
    surface.resize((surface.width // 2, surface.height // 2), Image.Resampling.BOX).save(packed, "JPEG", quality=95)
    normal_data = normal.read_bytes()
    with Image.open(normal) as full_normal:
        if full_normal.width > texture_size:
            smaller = io.BytesIO()
            shrunk(full_normal.convert("RGB"), texture_size).save(smaller, "JPEG", quality=95)
            normal_data = smaller.getvalue()
    return [
        ("image/png", color_height.getvalue()),
        ("image/jpeg", normal_data),
        ("image/jpeg", packed.getvalue()),
    ]
