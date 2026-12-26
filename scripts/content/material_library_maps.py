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


def pack_maps(sources, gain, is_dyed, texture_size):
    """(media type, bytes) of the color with height, the normal and the occlusion-roughness-metallic map of a scan, from
    its color, normal, "arm" and height files. No map is wider than texture_size."""
    color, normal, arm, height = sources
    image = shrunk(Image.open(color).convert("RGB"), texture_size)
    if is_dyed:
        grey = np.asarray(image.convert("L"), dtype=np.float32)
        image = Image.fromarray(np.clip(grey * (225.0 / grey.mean()), 0, 255).astype(np.uint8)).convert("RGB")
    image = image.point(
        [min(255, round(value * channel_gain ** (1 / 2.2))) for channel_gain in gain for value in range(256)]
    )
    levels = np.asarray(Image.open(height).convert("L").resize(image.size), dtype=np.float32)
    low, high = np.percentile(levels, (1, 99))
    image.putalpha(Image.fromarray((np.clip((levels - low) / max(high - low, 1.0), 0, 1) * 255).astype(np.uint8)))
    color_height = io.BytesIO()
    image.save(color_height, "PNG", compress_level=6)
    # Occlusion and roughness change slowly, so half the resolution looks the same.
    surface = shrunk(Image.open(arm).convert("RGB"), texture_size)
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
