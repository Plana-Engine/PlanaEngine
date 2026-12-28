"""Frames in a grid, as the flipbook of a particle plays them."""

import numpy as np
from PIL import Image


def to_srgb(linear):
    linear = np.clip(linear, 0.0, 1.0)
    return np.where(linear <= 0.0031308, 12.92 * linear, 1.055 * np.maximum(linear, 1e-9) ** (1 / 2.4) - 0.055)


def lay_out(frames, columns):
    """[frame, row, column, channel] as one picture, left to right and then down."""
    count, height, width, channels = frames.shape
    grid = frames.reshape(count // columns, columns, height, width, channels).swapaxes(1, 2)
    return grid.reshape(count // columns * height, columns * width, channels)


def save_sheet(frames, columns, path):
    pixels = np.clip(lay_out(frames, columns) * 255 + 0.5, 0, 255).astype(np.uint8)
    Image.fromarray(pixels).save(path, optimize=True)
    print(f"[make_effect_texture] wrote {path}: {path.stat().st_size / 1e6:.1f} MB")
