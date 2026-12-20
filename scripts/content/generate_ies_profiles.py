#!/usr/bin/env python3
"""Generates the engine's IES light profiles into content/lights/ies/ (self-made, CC0-equivalent).

The build cooks every .ies file there to the texture key engine://lights/ies/<name> (tools/cooker/CMakeLists.txt),
which a SpotLight names in its ies_profile_path. Each file is IES LM-63-2002 with type C photometry: vertical angle 0
is the fixture's aim, horizontal angle 0 is the light's local +X and 90 its local +Y.

- downlight.ies: a recessed downlight, a bright core with a soft shoulder that ends near 55 degrees.
- halo_rings.ies: a reflector lamp whose beam breaks into concentric bright and dark rings.
- wall_washer.ies: an asymmetric wash that throws most of its light toward horizontal angle 0 (the light's +X).

Run from the repository root: python scripts/content/generate_ies_profiles.py
The output is deterministic, so running it again rewrites the same files.
"""

import math
import os

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUTPUT_DIRECTORY = os.path.join(REPO_ROOT, "content", "lights", "ies")
VERTICAL_ANGLES = [step * 2.5 for step in range(37)]  # 0..90 degrees
PEAK_CANDELA = 1000.0


def _smoothstep(edge0, edge1, x):
    t = min(max((x - edge0) / (edge1 - edge0), 0.0), 1.0)
    return t * t * (3.0 - 2.0 * t)


def _number_lines(values):
    lines = []
    for start in range(0, len(values), 10):
        lines.append(" ".join(f"{value:.2f}" for value in values[start : start + 10]))
    return lines


def _write_profile(name, description, horizontal_angles, candela):
    """candela(vertical_deg, horizontal_deg) gives the relative intensity in [0, 1]."""
    lines = [
        "IESNA:LM-63-2002",
        "[TEST] PlanaEngine generated profile",
        "[MANUFAC] PlanaEngine",
        f"[LUMCAT] {name}",
        f"[LUMINAIRE] {description}",
        "TILT=NONE",
        f"1 -1 1 {len(VERTICAL_ANGLES)} {len(horizontal_angles)} 1 2 0 0 0",
        "1 1 100",
    ]
    lines += _number_lines(VERTICAL_ANGLES)
    lines += _number_lines(horizontal_angles)
    for horizontal in horizontal_angles:
        values = [PEAK_CANDELA * candela(vertical, horizontal) for vertical in VERTICAL_ANGLES]
        lines += _number_lines(values)
    path = os.path.join(OUTPUT_DIRECTORY, f"{name}.ies")
    with open(path, "w", encoding="ascii", newline="\n") as file:
        file.write("\n".join(lines) + "\n")
    print(f"wrote {os.path.relpath(path, REPO_ROOT)}")


def _downlight(vertical, _horizontal):
    core = math.exp(-((vertical / 18.0) ** 2))
    shoulder = 0.35 * (1.0 - _smoothstep(30.0, 55.0, vertical))
    return min(core + shoulder, 1.0)


def _halo_rings(vertical, _horizontal):
    envelope = 1.0 - _smoothstep(35.0, 60.0, vertical)
    rings = 0.55 + 0.45 * math.cos(math.radians(vertical) * 22.0)
    return envelope * (0.25 + 0.75 * rings) if vertical > 4.0 else envelope


def _wall_washer(vertical, horizontal):
    toward_wall = 0.5 + 0.5 * math.cos(math.radians(horizontal))
    reach = 25.0 + 40.0 * toward_wall
    falloff = 1.0 - _smoothstep(reach - 15.0, reach, vertical)
    return falloff * (0.3 + 0.7 * toward_wall)


def main():
    os.makedirs(OUTPUT_DIRECTORY, exist_ok=True)
    _write_profile("downlight", "Recessed downlight", [0.0], _downlight)
    _write_profile("halo_rings", "Reflector lamp with ringed beam", [0.0], _halo_rings)
    _write_profile("wall_washer", "Asymmetric wall washer", [step * 22.5 for step in range(9)], _wall_washer)


if __name__ == "__main__":
    main()
