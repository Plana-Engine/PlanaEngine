#!/usr/bin/env python3
"""Converts BMP and TGA images (common in MMD models) to PNG, using only the standard library.

The engine cooker reads PNG / JPEG only, so scripts/convert_pmx_to_gltf.py turns every BMP / TGA
texture it meets into PNG with this module instead of dropping it.

Supported:
  BMP  uncompressed 1 / 4 / 8-bit palette, 16 / 24 / 32-bit (BI_RGB or BI_BITFIELDS), bottom-up or top-down
  TGA  types 1 / 2 / 3 (color-mapped, true-color, grayscale) and their RLE forms 9 / 10 / 11,
       8 / 15 / 16 / 24 / 32-bit pixels, either vertical origin
Not supported (raises ValueError): RLE-compressed BMP, embedded JPEG / PNG BMP, right-to-left TGA.

Alpha: the PNG is RGBA only when the image has a real alpha channel that is not fully opaque.
A 32-bit BMP whose alpha bytes are all 0 is treated as opaque (many tools write 0 there).

Usage:
  python scripts/bmp_tga_to_png.py <input.bmp|input.tga> <output.png>
"""

import struct
import sys
import zlib


class Image:
    """8-bit RGB or RGBA pixels, rows top to bottom."""

    def __init__(self, width, height, channels, pixels):
        self.width = width
        self.height = height
        self.channels = channels  # 3 or 4
        self.pixels = pixels  # bytes, width * height * channels


def _finish(width, height, rgba_rows, has_alpha_channel, zero_alpha_means_opaque):
    """rgba_rows: list of bytearray RGBA rows, top to bottom."""
    data = b"".join(rgba_rows)
    if has_alpha_channel:
        alpha = data[3::4]
        if zero_alpha_means_opaque and alpha.count(0) == len(alpha):
            has_alpha_channel = False
        elif alpha.count(255) == len(alpha):
            has_alpha_channel = False
    if has_alpha_channel:
        return Image(width, height, 4, data)
    rgb = bytearray(width * height * 3)
    rgb[0::3] = data[0::4]
    rgb[1::3] = data[1::4]
    rgb[2::3] = data[2::4]
    return Image(width, height, 3, bytes(rgb))


def _expand_bits(value, bits):
    """Scales a bits-wide channel value to 0..255."""
    if bits <= 0:
        return 255
    maximum = (1 << bits) - 1
    return (value * 255 + maximum // 2) // maximum


def _mask_shift(mask):
    if mask == 0:
        return 0, 0
    shift = (mask & -mask).bit_length() - 1
    return shift, bin(mask).count("1")


# ---------------------------------------------------------------------------------------------- BMP
def decode_bmp(data):
    if data[:2] != b"BM":
        raise ValueError("not a BMP file")
    pixel_offset = struct.unpack_from("<I", data, 10)[0]
    header_size = struct.unpack_from("<I", data, 14)[0]
    if header_size == 12:  # BITMAPCOREHEADER
        width, height, _, bpp = struct.unpack_from("<HhHH", data, 18)
        compression, colors_used, palette_entry = 0, 0, 3
    else:
        width, height, _, bpp, compression = struct.unpack_from("<iiHHI", data, 18)
        colors_used = struct.unpack_from("<I", data, 46)[0]
        palette_entry = 4
    if compression not in (0, 3, 6):
        raise ValueError(f"unsupported BMP compression {compression}")
    top_down = height < 0
    height = abs(height)
    if width <= 0 or height == 0:
        raise ValueError("empty BMP")

    masks = None
    has_alpha = False
    if bpp in (16, 32):
        if compression in (3, 6):
            if header_size >= 52:
                masks = struct.unpack_from("<IIII" if header_size >= 56 else "<III", data, 54)
            else:  # masks follow a 40-byte header
                masks = struct.unpack_from("<III", data, 14 + header_size)
            if len(masks) == 3:
                masks = masks + (0,)
        elif bpp == 16:
            masks = (0x7C00, 0x03E0, 0x001F, 0)
        else:
            masks = (0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)
        has_alpha = masks[3] != 0

    palette = None
    if bpp <= 8:
        count = colors_used or (1 << bpp)
        start = 14 + header_size
        palette = [data[start + i * palette_entry : start + i * palette_entry + 3] for i in range(count)]
        tables = [bytearray(256), bytearray(256), bytearray(256)]
        for i, (b, g, r) in enumerate(palette[:256]):
            tables[0][i], tables[1][i], tables[2][i] = r, g, b

    stride = ((width * bpp + 31) // 32) * 4
    rows = []
    for y in range(height):
        source_row = y if top_down else height - 1 - y
        row = data[pixel_offset + source_row * stride : pixel_offset + (source_row + 1) * stride]
        out = bytearray(width * 4)
        if bpp == 24:
            out[0::4] = row[2 : width * 3 : 3]
            out[1::4] = row[1 : width * 3 : 3]
            out[2::4] = row[0 : width * 3 : 3]
            out[3::4] = b"\xff" * width
        elif bpp == 32 and masks == (0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000):
            out[0::4] = row[2 : width * 4 : 4]
            out[1::4] = row[1 : width * 4 : 4]
            out[2::4] = row[0 : width * 4 : 4]
            out[3::4] = row[3 : width * 4 : 4]
        elif bpp in (16, 32):
            size = bpp // 8
            fields = [_mask_shift(mask) for mask in masks]
            for x in range(width):
                value = int.from_bytes(row[x * size : (x + 1) * size], "little")
                for channel, (shift, bits) in enumerate(fields):
                    if channel == 3 and bits == 0:
                        out[x * 4 + 3] = 255
                    else:
                        out[x * 4 + channel] = _expand_bits((value >> shift) & ((1 << bits) - 1), bits)
        elif bpp == 8:
            indices = bytes(row[:width])
            out[0::4] = indices.translate(tables[0])
            out[1::4] = indices.translate(tables[1])
            out[2::4] = indices.translate(tables[2])
            out[3::4] = b"\xff" * width
        elif bpp in (1, 4):
            per_byte = 8 // bpp
            mask = (1 << bpp) - 1
            for x in range(width):
                byte = row[x // per_byte]
                index = (byte >> (8 - bpp * (x % per_byte + 1))) & mask
                b, g, r = palette[index]
                out[x * 4 : x * 4 + 4] = bytes((r, g, b, 255))
        else:
            raise ValueError(f"unsupported BMP bit depth {bpp}")
        rows.append(out)
    return _finish(width, height, rows, has_alpha, zero_alpha_means_opaque=True)


# ---------------------------------------------------------------------------------------------- TGA
def decode_tga(data):
    if len(data) < 18:
        raise ValueError("not a TGA file")
    (
        id_length,
        colormap_type,
        image_type,
        map_first,
        map_length,
        map_entry_bits,
        _,
        _,
        width,
        height,
        bpp,
        descriptor,
    ) = struct.unpack_from("<BBBHHBHHHHBB", data, 0)
    base_type = image_type & ~8
    if base_type not in (1, 2, 3):
        raise ValueError(f"unsupported TGA image type {image_type}")
    if descriptor & 0x10:
        raise ValueError("right-to-left TGA is not supported")
    if width == 0 or height == 0:
        raise ValueError("empty TGA")
    offset = 18 + id_length

    def color_of(raw, bits):
        """raw little-endian pixel bytes -> (r, g, b, a)."""
        if bits == 8:
            return raw[0], raw[0], raw[0], 255
        if bits in (15, 16):
            value = raw[0] | (raw[1] << 8)
            alpha = 255 if bits == 15 or (value & 0x8000) else 0
            return (
                _expand_bits((value >> 10) & 31, 5),
                _expand_bits((value >> 5) & 31, 5),
                _expand_bits(value & 31, 5),
                alpha,
            )
        if bits == 24:
            return raw[2], raw[1], raw[0], 255
        if bits == 32:
            return raw[2], raw[1], raw[0], raw[3]
        raise ValueError(f"unsupported TGA pixel depth {bits}")

    palette = None
    if colormap_type == 1:
        entry_size = (map_entry_bits + 7) // 8
        palette = [
            color_of(data[offset + i * entry_size : offset + (i + 1) * entry_size], map_entry_bits)
            for i in range(map_length)
        ]
        offset += map_length * entry_size

    pixel_size = (bpp + 7) // 8
    count = width * height
    if image_type & 8:  # RLE
        raw = bytearray()
        while len(raw) < count * pixel_size:
            header = data[offset]
            offset += 1
            run = (header & 0x7F) + 1
            if header & 0x80:
                raw += data[offset : offset + pixel_size] * run
                offset += pixel_size
            else:
                raw += data[offset : offset + run * pixel_size]
                offset += run * pixel_size
        raw = bytes(raw[: count * pixel_size])
    else:
        raw = data[offset : offset + count * pixel_size]
    if len(raw) < count * pixel_size:
        raise ValueError("truncated TGA")

    alpha_bits = descriptor & 0x0F
    has_alpha = (bpp == 32 or (bpp == 16 and alpha_bits > 0)) and base_type == 2
    if palette is not None:
        has_alpha = map_entry_bits == 32 or (map_entry_bits == 16 and alpha_bits > 0)

    top_down = bool(descriptor & 0x20)
    rows = []
    row_bytes = width * pixel_size
    for y in range(height):
        source_row = y if top_down else height - 1 - y
        row = raw[source_row * row_bytes : (source_row + 1) * row_bytes]
        out = bytearray(width * 4)
        if base_type == 2 and bpp == 24:
            out[0::4] = row[2::3]
            out[1::4] = row[1::3]
            out[2::4] = row[0::3]
            out[3::4] = b"\xff" * width
        elif base_type == 2 and bpp == 32:
            out[0::4] = row[2::4]
            out[1::4] = row[1::4]
            out[2::4] = row[0::4]
            out[3::4] = row[3::4]
        elif base_type == 3 and bpp == 8:
            out[0::4] = row
            out[1::4] = row
            out[2::4] = row
            out[3::4] = b"\xff" * width
        else:
            for x in range(width):
                pixel = row[x * pixel_size : (x + 1) * pixel_size]
                if palette is not None:
                    index = int.from_bytes(pixel, "little") - map_first
                    rgba = palette[index] if 0 <= index < len(palette) else (0, 0, 0, 255)
                else:
                    rgba = color_of(pixel, bpp if bpp != 16 or alpha_bits else 15)
                out[x * 4 : x * 4 + 4] = bytes(rgba)
        rows.append(out)
    return _finish(width, height, rows, has_alpha, zero_alpha_means_opaque=False)


# ---------------------------------------------------------------------------------------------- PNG
def encode_png(image):
    color_type = 6 if image.channels == 4 else 2
    row_bytes = image.width * image.channels
    raw = bytearray()
    for y in range(image.height):
        raw.append(0)  # filter: none
        raw += image.pixels[y * row_bytes : (y + 1) * row_bytes]

    def chunk(kind, payload):
        body = kind + payload
        return struct.pack(">I", len(payload)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", image.width, image.height, 8, color_type, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", header)
        + chunk(b"IDAT", zlib.compress(bytes(raw), 6))
        + chunk(b"IEND", b"")
    )


def decode(path):
    with open(path, "rb") as handle:
        data = handle.read()
    # Sniff the content: MMD models sometimes name a BMP ".tga" or the other way round.
    if data[:2] == b"BM":
        return decode_bmp(data)
    return decode_tga(data)


def convert_file(input_path, output_path):
    """Writes input_path (BMP / TGA) as a PNG at output_path. Returns True when the PNG has alpha."""
    image = decode(input_path)
    with open(output_path, "wb") as handle:
        handle.write(encode_png(image))
    return image.channels == 4


def main(argv):
    if len(argv) != 3:
        print(__doc__.strip().splitlines()[-1].strip(), file=sys.stderr)
        return 2
    convert_file(argv[1], argv[2])
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
