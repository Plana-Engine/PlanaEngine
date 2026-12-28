"""The height of a scan that comes without a height map, from its normal map."""

import numpy as np
from PIL import Image

LONGEST_WAVE_M = 0.6  # A normal map's errors add up over a distance; what is wider than a few bricks is mostly drift.
STEEPEST_SLOPE = 4.0
DEEPEST_PERCENTILE = 10


def integrate_normals(normal_map, texel_m, smoothing_m):
    """The surface in meters whose slopes fit those of a repeating OpenGL normal map best (Frankot and Chellappa 1988).

    smoothing_m is the radius under which detail is left to the normal map: seen at a grazing angle, a relief of noise
    turns every edge into teeth.
    """
    normals = np.asarray(normal_map.convert("RGB"), dtype=np.float64) / 127.5 - 1.0
    up = np.maximum(normals[..., 2], 1e-3)
    slope_x = np.clip(-normals[..., 0] / up, -STEEPEST_SLOPE, STEEPEST_SLOPE)
    slope_y = np.clip(normals[..., 1] / up, -STEEPEST_SLOPE, STEEPEST_SLOPE)  # Rows run down, green points up.
    rows, columns = slope_x.shape
    wave_x = 2.0 * np.pi * np.fft.rfftfreq(columns, texel_m)[None, :]
    wave_y = 2.0 * np.pi * np.fft.fftfreq(rows, texel_m)[:, None]
    squared = wave_x**2 + wave_y**2
    squared[0, 0] = 1.0
    heights = -1j * (wave_x * np.fft.rfft2(slope_x) + wave_y * np.fft.rfft2(slope_y)) / squared
    drift = np.exp(-0.5 * squared * (LONGEST_WAVE_M / (2.0 * np.pi)) ** 2)
    heights *= (1.0 - drift) * np.exp(-0.5 * squared * smoothing_m**2)
    heights[0, 0] = 0.0
    return np.fft.irfft2(heights, s=(rows, columns))


def write_color_with_height(path, color, normal_map, tile_m, smoothing_m):
    """Writes the color with the height in alpha, 0 low to 1 high as LayeredSurface.slang and the material library have
    it, and returns the meters between the two: the material's relief_depth_m.

    Holes deeper than nine tenths of the surface are filled up to there. From the side a relief smears the picture over
    their steep walls.
    """
    image = Image.open(color).convert("RGB")
    normals = Image.open(normal_map)
    heights = integrate_normals(normals, tile_m / normals.width, smoothing_m)
    low, high = np.percentile(heights, (DEEPEST_PERCENTILE, 99))
    levels = np.clip((heights - low) / max(high - low, 1e-6), 0.0, 1.0) * 255.0
    image.putalpha(Image.fromarray(np.round(levels).astype(np.uint8)).resize(image.size))
    path.parent.mkdir(parents=True, exist_ok=True)
    image.save(path, "PNG", compress_level=6)
    return float(high - low)
