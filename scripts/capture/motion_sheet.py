"""Draws what a motion variant did as still sheets an AI can read in one look (used by motion_variants.py).

Bodies are drawn from the recorded bones, not rendered: a sheet takes under a second and needs no GPU. The left side of
the body is orange, the right side blue; a foot on the ground has a dark sole.
"""

import types

import numpy as np
from PIL import Image, ImageDraw, ImageFont

LEFT, RIGHT, TORSO, GHOST = (214, 104, 44), (44, 110, 204), (92, 92, 96), (196, 196, 200)
INK, FAINT, PAPER = (28, 28, 28), (222, 222, 224), (252, 252, 250)
GOOD, WARN, BAD = (60, 150, 84), (232, 170, 40), (200, 44, 36)
LIMBS = (
    ("RightShoulder", "RightUpperArm", 0.05, "right"),
    ("RightUpperArm", "RightLowerArm", 0.05, "right"),
    ("RightLowerArm", "RightHand", 0.04, "right"),
    ("RightUpperLeg", "RightLowerLeg", 0.075, "right"),
    ("RightLowerLeg", "RightFoot", 0.055, "right"),
    ("RightFoot", "RightToes", 0.05, "right"),
    ("Hips", "Spine", 0.13, "torso"),
    ("Spine", "Chest", 0.13, "torso"),
    ("Chest", "UpperChest", 0.14, "torso"),
    ("UpperChest", "Neck", 0.10, "torso"),
    ("Neck", "Head", 0.07, "torso"),
    ("LeftShoulder", "LeftUpperArm", 0.05, "left"),
    ("LeftUpperArm", "LeftLowerArm", 0.05, "left"),
    ("LeftLowerArm", "LeftHand", 0.04, "left"),
    ("LeftUpperLeg", "LeftLowerLeg", 0.075, "left"),
    ("LeftLowerLeg", "LeftFoot", 0.055, "left"),
    ("LeftFoot", "LeftToes", 0.05, "left"),
)
COLORS = {"left": LEFT, "right": RIGHT, "torso": TORSO}
SOLE_CONTACT_M = 0.04
VIEW_YAW_RAD = np.radians(55.0)
VIEW_PITCH_RAD = np.radians(12.0)


def _font(size):
    return ImageFont.load_default(size)


class View:
    """An orthographic camera that looks at the travel direction from the side and slightly from the front."""

    def __init__(self, travel_yaw_rad):
        yaw = travel_yaw_rad + VIEW_YAW_RAD
        self.right = np.array([np.cos(yaw), 0.0, -np.sin(yaw)])
        into = np.array([-np.sin(yaw), 0.0, -np.cos(yaw)])
        self.up = np.cos(VIEW_PITCH_RAD) * np.array([0.0, 1.0, 0.0]) + np.sin(VIEW_PITCH_RAD) * into
        self.depth = np.cos(VIEW_PITCH_RAD) * into - np.sin(VIEW_PITCH_RAD) * np.array([0.0, 1.0, 0.0])

    def project(self, points, anchor, origin, scale):
        """points [..., 3] to pixels; the world point anchor lands on the pixel origin."""
        offset = np.asarray(points) - anchor
        x = origin[0] + scale * offset @ self.right
        y = origin[1] - scale * offset @ self.up
        return np.stack([x, y], axis=-1)


def draw_body(draw, view, body, anchor, origin, scale, tint=None, ground_y=None):
    """Draws one pose ({bone: xyz}); tint draws it in that single color (a ghost)."""
    order = sorted(LIMBS, key=lambda limb: -float((body[limb[0]] + body[limb[1]]) @ view.depth))
    for start, end, width_m, side in order:
        a, b = view.project([body[start], body[end]], anchor, origin, scale)
        width = max(2, round(width_m * scale))
        color = tint or COLORS[side]
        draw.line([tuple(a), tuple(b)], fill=color, width=width)
        for x, y in (a, b):
            draw.ellipse([x - width / 2, y - width / 2, x + width / 2, y + width / 2], fill=color)
    x, y = view.project(body["Head"] + np.array([0.0, 0.08, 0.0]), anchor, origin, scale)
    radius = 0.11 * scale
    draw.ellipse([x - radius, y - radius, x + radius, y + radius], fill=tint or TORSO)
    if ground_y is None or tint:
        return
    for side in ("Left", "Right"):
        if body[f"{side}Toes"][1] - ground_y < SOLE_CONTACT_M:
            heel = body[f"{side}Foot"] * np.array([1.0, 0.0, 1.0]) + np.array([0.0, ground_y, 0.0])
            toes = body[f"{side}Toes"] * np.array([1.0, 0.0, 1.0]) + np.array([0.0, ground_y, 0.0])
            a, b = view.project([heel, toes], anchor, origin, scale)
            draw.line([tuple(a), tuple(b)], fill=INK, width=max(2, round(0.02 * scale)))


def body_at(bones, frame):
    return {name: points[frame] for name, points in bones.items()}


def _pelvis_yaw(body):
    left = body["LeftUpperLeg"] - body["RightUpperLeg"]
    return np.arctan2(-left[2], left[0])


def facing_like(body, other):
    """Turns body about the vertical axis so its pelvis faces the way the other's does."""
    turn = _pelvis_yaw(other) - _pelvis_yaw(body)
    cos, sin = np.cos(turn), np.sin(turn)
    rotation = np.array([[cos, 0.0, sin], [0.0, 1.0, 0.0], [-sin, 0.0, cos]])
    return {name: rotation @ point for name, point in body.items()}


def travel_yaw(points):
    """Direction (+Z = 0, +X = 90 deg) the ground points travel over the whole span; 0 when they stay."""
    step = points[-1] - points[0]
    return float(np.arctan2(step[0], step[2])) if np.hypot(step[0], step[2]) > 0.3 else 0.0


def _distance_color(value):
    return GOOD if value <= 1.0 else WARN if value <= 1.5 else BAD


def scenario_row(scenario, first, end, distance, title, width=1500, poses=12, height=250):
    """One scenario from tick first to end: poses at even times, and under them the human distance of every tick with
    a line where another clip starts. distance None draws the poses alone."""
    image = Image.new("RGB", (width, height), PAPER)
    draw = ImageDraw.Draw(image)
    draw.text((8, 4), title, fill=INK, font=_font(17))
    ticks = np.linspace(first, end - 1, poses).round().astype(int)
    ground_y = float(np.min(scenario.bones["LeftToes"][first:end, 1]))
    yaw = float(np.arctan2(*(scenario.bones["LeftToes"][first] - scenario.bones["LeftFoot"][first])[[0, 2]]))
    path = scenario.capsule_m[max(0, first - 30) : first + 1]
    view = View(travel_yaw(path) if np.hypot(*(path[-1] - path[0])[[0, 2]]) > 0.3 else yaw)
    cell = width / poses
    scale = min(88.0, (height - 78) / 1.95)
    floor = height - 46
    draw.line([(0, floor), (width, floor)], fill=FAINT, width=1)
    for column, tick in enumerate(ticks):
        body = body_at(scenario.bones, tick)
        anchor = np.array([body["Hips"][0], ground_y, body["Hips"][2]])
        origin = (cell * (column + 0.5), floor)
        draw_body(draw, view, body, anchor, origin, scale, ground_y=ground_y)
        time_sec = (tick - scenario.action_tick) / scenario.hz
        label = f"{time_sec:+.2f}s" if distance is None else f"{time_sec:+.2f}s  x{distance[tick]:.1f}"
        color = INK if distance is None else _distance_color(distance[tick])
        draw.text((cell * column + 6, floor + 3), label, fill=color, font=_font(13))
    if distance is None:
        return image

    def left(tick):
        return (tick - first) / max(1, end - first) * width

    for tick in range(first, end):
        bar = min(18.0, 6.0 * float(distance[tick]))
        draw.rectangle([left(tick), height - 4 - bar, left(tick + 1), height - 4], fill=_distance_color(distance[tick]))
    for tick in range(first + 1, end):
        if scenario.animation[tick] != scenario.animation[tick - 1]:
            draw.line([(left(tick), height - 26), (left(tick), height)], fill=INK, width=1)
    return image


def clip_row(bones, hz, title):
    """A whole clip as one row of poses."""
    clip = types.SimpleNamespace(bones=bones, capsule_m=bones["Hips"], hz=hz, action_tick=0)
    return scenario_row(clip, 0, len(clip.capsule_m), None, title)


def moment_row(scenario, tick, distance, human, title, width=1500, height=330):
    """The ticks around one bad moment, each over the pose of the tick before (gray), then the closest human pose."""
    image = Image.new("RGB", (width, height), PAPER)
    draw = ImageDraw.Draw(image)
    draw.text((8, 4), title, fill=INK, font=_font(17))
    offsets = (-9, -6, -3, -1, 0, 1, 3, 6)
    last = len(scenario.capsule_m) - 1
    cell = width / (len(offsets) + 1)
    scale, floor = (height - 78) / 1.95, height - 30
    ground_y = float(np.min(scenario.bones["LeftToes"][:, 1]))
    path = scenario.capsule_m[max(0, tick - 20) : tick + 1]
    toes = scenario.bones["LeftToes"][tick] - scenario.bones["LeftFoot"][tick]
    moved = np.hypot(*(path[-1] - path[0])[[0, 2]]) > 0.3
    view = View(travel_yaw(path) if moved else float(np.arctan2(toes[0], toes[2])))
    draw.line([(0, floor), (width, floor)], fill=FAINT, width=1)
    for column, offset in enumerate(offsets):
        at = int(np.clip(tick + offset, 1, last))
        body, before = body_at(scenario.bones, at), body_at(scenario.bones, at - 1)
        anchor = np.array([body["Hips"][0], ground_y, body["Hips"][2]])
        origin = (cell * (column + 0.5), floor)
        draw_body(draw, view, before, anchor, origin, scale, tint=GHOST)
        draw_body(draw, view, body, anchor, origin, scale, ground_y=ground_y)
        draw.text(
            (cell * column + 6, floor + 6),
            f"{offset:+d} tick  x{distance[at]:.1f}",
            fill=_distance_color(distance[at]),
            font=_font(14),
        )
    draw.line([(cell * len(offsets), 30), (cell * len(offsets), height)], fill=FAINT, width=2)
    human = facing_like(human, body_at(scenario.bones, tick))
    anchor = np.array([human["Hips"][0], 0.0, human["Hips"][2]])
    draw_body(draw, view, human, anchor, (cell * (len(offsets) + 0.5), floor), scale, ground_y=0.0)
    draw.text((cell * len(offsets) + 6, floor + 6), "closest human", fill=INK, font=_font(14))
    return image


def stack(rows, path):
    width = max(row.width for row in rows)
    sheet = Image.new("RGB", (width, sum(row.height + 2 for row in rows)), FAINT)
    y = 0
    for row in rows:
        sheet.paste(row, (0, y))
        y += row.height + 2
    sheet.save(path)
    return path
