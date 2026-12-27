"""Compares pictures with a reference: compare_pictures.py <reference> <picture>..."""
import pathlib, sys
import numpy as np
from PIL import Image


def read(path):
    return np.asarray(Image.open(path).convert("RGB")).astype(int)


reference = read(sys.argv[1])
for path in sys.argv[2:]:
    if pathlib.Path(path).exists():
        apart = abs(read(path) - reference).max(axis=2)
        print(f"{path}: mean difference {apart.mean():.3f} of 255, {(apart > 8).mean():.4%} of the pixels differ by more than 8")
