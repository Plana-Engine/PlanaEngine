#!/usr/bin/env python3
"""Draws the engine's input prompt icons (key caps, mouse buttons, gamepad buttons) into
engine/content/ui/input_prompts.

The engine draws its own icons instead of shipping a third-party pack. Run it again after changing a shape:
    python3 scripts/content/generate_input_prompt_icons.py
Needs Pillow. Labels use the engine's own font (engine/content/fonts/pretendard). Every icon is 128x128 RGBA, drawn at
4x and scaled down so edges stay smooth.
"""

from __future__ import annotations

import math
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFont

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from no_arguments import refuse_arguments  # noqa: E402

REPO_ROOT = Path(__file__).resolve().parents[2]
OUTPUT_FOLDER = REPO_ROOT / "engine/content" / "ui" / "input_prompts"
FONT_PATH = REPO_ROOT / "engine/content" / "fonts" / "pretendard" / "Pretendard-SemiBold.otf"

SIZE = 128
SCALE = 4
S = SIZE * SCALE

INK = (31, 31, 31, 255)
PAPER = (237, 237, 237, 255)
PAPER_SHADE = (178, 178, 178, 255)
PAD_BODY = (42, 42, 46, 255)
PAD_RING = (237, 237, 237, 255)
ACCENT = (255, 255, 255, 255)
MUTED = (120, 120, 128, 255)


def font(px: float) -> ImageFont.FreeTypeFont:
    return ImageFont.truetype(str(FONT_PATH), int(px * SCALE))


def canvas() -> tuple[Image.Image, ImageDraw.ImageDraw]:
    image = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    return image, ImageDraw.Draw(image)


def save(image: Image.Image, family: str, name: str) -> None:
    folder = OUTPUT_FOLDER / family
    folder.mkdir(parents=True, exist_ok=True)
    image.resize((SIZE, SIZE), Image.LANCZOS).save(folder / f"{name}.png")


def px(value: float) -> int:
    return int(round(value * SCALE))


def text_center(draw: ImageDraw.ImageDraw, center: tuple[float, float], label: str, size: float, fill) -> None:
    face = font(size)
    while draw.textlength(label, font=face) > px(84) and size > 12:
        size -= 2
        face = font(size)
    draw.text(
        (px(center[0]), px(center[1])),
        label,
        font=face,
        fill=fill,
        anchor="mm",
        stroke_width=px(1.0),
        stroke_fill=fill,
    )


# Keyboard ------------------------------------------------------------------------------------------------------------


def key_cap(label: str, size: float) -> Image.Image:
    image, draw = canvas()
    radius = px(18)
    draw.rounded_rectangle((px(10), px(16), px(118), px(118)), radius, fill=INK)
    draw.rounded_rectangle((px(14), px(20), px(114), px(114)), radius - px(4), fill=PAPER_SHADE)
    draw.rounded_rectangle((px(14), px(14), px(114), px(104)), radius - px(4), fill=PAPER)
    draw.rounded_rectangle((px(10), px(10), px(118), px(118)), radius, outline=INK, width=px(4))
    text_center(draw, (64, 59), label, size, INK)
    return image


def arrow_cap(angle_deg: float) -> Image.Image:
    image = key_cap("", 40)
    draw = ImageDraw.Draw(image)
    points = [(0.0, -22.0), (18.0, 4.0), (7.0, 4.0), (7.0, 22.0), (-7.0, 22.0), (-7.0, 4.0), (-18.0, 4.0)]
    rad = math.radians(angle_deg)
    rotated = [
        (px(64 + x * math.cos(rad) - y * math.sin(rad)), px(59 + x * math.sin(rad) + y * math.cos(rad)))
        for x, y in points
    ]
    draw.polygon(rotated, fill=INK)
    return image


KEYBOARD_LABELS: dict[str, tuple[str, float]] = {}
for letter in "abcdefghijklmnopqrstuvwxyz":
    KEYBOARD_LABELS[letter] = (letter.upper(), 52)
for digit in "0123456789":
    KEYBOARD_LABELS[f"digit{digit}"] = (digit, 52)
    KEYBOARD_LABELS[f"numpad{digit}"] = (f"Num{digit}", 30)
for number in range(1, 13):
    KEYBOARD_LABELS[f"f{number}"] = (f"F{number}", 40)
KEYBOARD_LABELS.update(
    {
        "space": ("Space", 28),
        "enter": ("Enter", 28),
        "escape": ("Esc", 36),
        "backspace": ("Bksp", 30),
        "tab": ("Tab", 34),
        "left_shift": ("Shift", 28),
        "right_shift": ("Shift", 28),
        "left_control": ("Ctrl", 32),
        "right_control": ("Ctrl", 32),
        "left_alt": ("Alt", 36),
        "right_alt": ("Alt", 36),
        "home": ("Home", 28),
        "end": ("End", 34),
        "page_up": ("PgUp", 30),
        "page_down": ("PgDn", 30),
        "insert": ("Ins", 34),
        "delete": ("Del", 34),
        "caps_lock": ("Caps", 30),
        "pause": ("Pause", 26),
        "minus": ("-", 56),
        "equals": ("=", 52),
        "left_bracket": ("[", 52),
        "right_bracket": ("]", 52),
        "backslash": ("\\", 48),
        "semicolon": (";", 52),
        "apostrophe": ("'", 52),
        "grave": ("`", 52),
        "comma": (",", 52),
        "period": (".", 52),
        "slash": ("/", 48),
        "numpad_add": ("Num+", 30),
        "numpad_subtract": ("Num-", 30),
        "numpad_multiply": ("Num*", 30),
        "numpad_divide": ("Num/", 30),
        "numpad_decimal": ("Num.", 30),
    }
)


def draw_keyboard() -> int:
    count = 0
    for name, (label, size) in KEYBOARD_LABELS.items():
        save(key_cap(label, size), "keyboard", name)
        count += 1
    for name, angle in (("up", 0), ("right", 90), ("down", 180), ("left", 270)):
        save(arrow_cap(angle), "keyboard", name)
        count += 1
    return count


# Mouse ---------------------------------------------------------------------------------------------------------------


def mouse(highlight: str) -> Image.Image:
    image, draw = canvas()
    body = (px(30), px(10), px(98), px(118))
    draw.rounded_rectangle(body, px(34), fill=PAPER, outline=INK, width=px(4))
    split_y = px(54)
    if highlight in ("left", "right"):
        left = highlight == "left"
        x0, x1 = (px(32), px(64)) if left else (px(64), px(96))
        mask = Image.new("L", (S, S), 0)
        ImageDraw.Draw(mask).rounded_rectangle(body, px(34), fill=255)
        fill = Image.new("L", (S, S), 0)
        ImageDraw.Draw(fill).rectangle((x0, px(10), x1, split_y), fill=255)
        mask = ImageChops.darker(mask, fill)
        image.paste(Image.new("RGBA", (S, S), INK), (0, 0), mask)
        draw = ImageDraw.Draw(image)
        draw.rounded_rectangle(body, px(34), outline=INK, width=px(4))
    draw.line((px(30), split_y, px(98), split_y), fill=INK, width=px(4))
    draw.line((px(64), px(10), px(64), split_y), fill=INK, width=px(4))
    wheel = (px(58), px(24), px(70), px(44))
    draw.rounded_rectangle(wheel, px(6), fill=INK if highlight == "middle" else PAPER, outline=INK, width=px(3))
    if highlight in ("x1", "x2"):
        text_center(draw, (64, 86), "4" if highlight == "x1" else "5", 34, INK)
    return image


def draw_mouse() -> int:
    for name in ("left", "right", "middle", "x1", "x2"):
        save(mouse(name), "mouse", name)
    return 5


# Gamepad -------------------------------------------------------------------------------------------------------------


def face_button() -> tuple[Image.Image, ImageDraw.ImageDraw]:
    image, draw = canvas()
    draw.ellipse((px(8), px(8), px(120), px(120)), fill=PAD_BODY, outline=PAD_RING, width=px(5))
    return image, draw


def letter_button(letter: str, color) -> Image.Image:
    image, draw = face_button()
    text_center(draw, (64, 62), letter, 56, color)
    return image


def symbol_button(symbol: str, color) -> Image.Image:
    image, draw = face_button()
    width = px(9)
    if symbol == "cross":
        draw.line((px(42), px(42), px(86), px(86)), fill=color, width=width)
        draw.line((px(86), px(42), px(42), px(86)), fill=color, width=width)
    elif symbol == "circle":
        draw.ellipse((px(40), px(40), px(88), px(88)), outline=color, width=width)
    elif symbol == "square":
        draw.rectangle((px(42), px(42), px(86), px(86)), outline=color, width=width)
    elif symbol == "triangle":
        draw.polygon([(px(64), px(36)), (px(92), px(84)), (px(36), px(84))], outline=color, width=width)
    return image


def bumper(label: str) -> Image.Image:
    image, draw = canvas()
    draw.rounded_rectangle((px(6), px(30), px(122), px(98)), px(22), fill=PAD_BODY, outline=PAD_RING, width=px(5))
    text_center(draw, (64, 63), label, 40, ACCENT)
    return image


def trigger(label: str) -> Image.Image:
    image, draw = canvas()
    draw.rounded_rectangle((px(20), px(6), px(108), px(118)), px(30), fill=PAD_BODY, outline=PAD_RING, width=px(5))
    draw.rounded_rectangle((px(20), px(70), px(108), px(118)), px(8), fill=PAD_BODY, outline=PAD_RING, width=px(5))
    draw.rectangle((px(25), px(60), px(103), px(80)), fill=PAD_BODY)
    text_center(draw, (64, 60), label, 40, ACCENT)
    return image


def stick(label: str, pressed: bool) -> Image.Image:
    image, draw = canvas()
    draw.ellipse((px(8), px(8), px(120), px(120)), fill=PAD_BODY, outline=PAD_RING, width=px(5))
    draw.ellipse((px(28), px(28), px(100), px(100)), outline=MUTED, width=px(4))
    text_center(draw, (64, 62), label, 36, ACCENT)
    if pressed:
        draw.polygon([(px(64), px(124)), (px(52), px(108)), (px(76), px(108))], fill=ACCENT)
    return image


def stick_direction(label: str, angle_deg: float) -> Image.Image:
    image = stick(label, pressed=False)
    draw = ImageDraw.Draw(image)
    rad = math.radians(angle_deg)
    # The arrow head sits on the stick's rim, drawn pointing up and turned around the icon's center.
    points = [(0.0, -61.0), (17.0, -38.0), (-17.0, -38.0)]
    rotated = [
        (px(64 + x * math.cos(rad) - y * math.sin(rad)), px(64 + x * math.sin(rad) + y * math.cos(rad)))
        for x, y in points
    ]
    draw.polygon(rotated, fill=ACCENT)
    return image


def pill(label: str, icon: str | None = None) -> Image.Image:
    image, draw = canvas()
    draw.rounded_rectangle((px(6), px(36), px(122), px(92)), px(28), fill=PAD_BODY, outline=PAD_RING, width=px(5))
    if icon == "menu":
        for y in (52, 64, 76):
            draw.line((px(44), px(y), px(84), px(y)), fill=ACCENT, width=px(6))
    elif icon == "view":
        draw.rectangle((px(42), px(48), px(72), px(72)), outline=ACCENT, width=px(5))
        draw.rectangle((px(56), px(58), px(86), px(82)), fill=PAD_BODY, outline=ACCENT, width=px(5))
    elif icon == "plus":
        draw.line((px(46), px(64), px(82), px(64)), fill=ACCENT, width=px(9))
        draw.line((px(64), px(46), px(64), px(82)), fill=ACCENT, width=px(9))
    elif icon == "minus":
        draw.line((px(46), px(64), px(82), px(64)), fill=ACCENT, width=px(9))
    else:
        text_center(draw, (64, 63), label, 26, ACCENT)
    return image


def dpad(direction: str) -> Image.Image:
    image, draw = canvas()
    arms = {
        "up": (44, 6, 84, 54),
        "down": (44, 74, 84, 122),
        "left": (6, 44, 54, 84),
        "right": (74, 44, 122, 84),
    }
    draw.rectangle((px(44), px(44), px(84), px(84)), fill=PAD_BODY)
    for name, (x0, y0, x1, y1) in arms.items():
        fill = ACCENT if name == direction else PAD_BODY
        draw.rounded_rectangle((px(x0), px(y0), px(x1), px(y1)), px(8), fill=fill, outline=PAD_RING, width=px(5))
    draw.rectangle((px(48), px(48), px(80), px(80)), fill=PAD_BODY)
    return image


# Buttons by family: (south, east, west, north), shoulders, triggers, sticks, start, back.
XBOX_COLORS = {"a": (108, 194, 74, 255), "b": (226, 70, 63, 255), "x": (58, 141, 222, 255), "y": (242, 194, 48, 255)}
PLAYSTATION_COLORS = {
    "cross": (127, 167, 230, 255),
    "circle": (232, 99, 107, 255),
    "square": (216, 138, 198, 255),
    "triangle": (79, 193, 166, 255),
}


def draw_family(family: str) -> int:
    images: dict[str, Image.Image] = {}
    if family == "xbox":
        for name, letter in (("south", "a"), ("east", "b"), ("west", "x"), ("north", "y")):
            images[name] = letter_button(letter.upper(), XBOX_COLORS[letter])
        labels = {"shoulder": ("LB", "RB"), "trigger": ("LT", "RT"), "stick": ("LS", "RS"), "stick_move": ("L", "R")}
        images["start"] = pill("", "menu")
        images["back"] = pill("", "view")
    elif family == "playstation":
        for name, symbol in (("south", "cross"), ("east", "circle"), ("west", "square"), ("north", "triangle")):
            images[name] = symbol_button(symbol, PLAYSTATION_COLORS[symbol])
        labels = {"shoulder": ("L1", "R1"), "trigger": ("L2", "R2"), "stick": ("L3", "R3"), "stick_move": ("L", "R")}
        images["start"] = pill("", "menu")
        images["back"] = pill("CREATE")
    elif family == "switch":
        for name, letter in (("south", "B"), ("east", "A"), ("west", "Y"), ("north", "X")):
            images[name] = letter_button(letter, ACCENT)
        labels = {"shoulder": ("L", "R"), "trigger": ("ZL", "ZR"), "stick": ("L", "R"), "stick_move": ("L", "R")}
        images["start"] = pill("", "plus")
        images["back"] = pill("", "minus")
    else:
        raise ValueError(f"unknown gamepad family {family}")
    images["left_shoulder"] = bumper(labels["shoulder"][0])
    images["right_shoulder"] = bumper(labels["shoulder"][1])
    images["left_trigger"] = trigger(labels["trigger"][0])
    images["right_trigger"] = trigger(labels["trigger"][1])
    images["left_stick"] = stick(labels["stick"][0], pressed=True)
    images["right_stick"] = stick(labels["stick"][1], pressed=True)
    images["left_stick_move"] = stick(labels["stick_move"][0], pressed=False)
    images["right_stick_move"] = stick(labels["stick_move"][1], pressed=False)
    for direction, angle in (("up", 0), ("right", 90), ("down", 180), ("left", 270)):
        images[f"left_stick_{direction}"] = stick_direction(labels["stick_move"][0], angle)
        images[f"dpad_{direction}"] = dpad(direction)
    for name, image in images.items():
        save(image, family, name)
    return len(images)


def main() -> int:
    if not FONT_PATH.exists():
        print(f"missing font {FONT_PATH}", file=sys.stderr)
        return 1
    total = draw_keyboard() + draw_mouse()
    for family in ("xbox", "playstation", "switch"):
        total += draw_family(family)
    print(f"wrote {total} icons under {OUTPUT_FOLDER.relative_to(REPO_ROOT)}")
    return 0


if __name__ == "__main__":
    refuse_arguments(__doc__)
    sys.exit(main())
