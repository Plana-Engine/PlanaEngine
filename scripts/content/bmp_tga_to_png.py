#!/usr/bin/env python3
"""Converts BMP and TGA images (common in MMD models) to PNG, using only the standard library.

The engine cooker reads PNG / JPEG only, so scripts/content/convert_pmx_to_gltf.py turns every BMP / TGA
texture it meets into PNG with this module instead of dropping it.

Supported:
  BMP  uncompressed 1 / 4 / 8-bit palette, 16 / 24 / 32-bit (BI_RGB or BI_BITFIELDS), bottom-up or top-down
  TGA  types 1 / 2 / 3 (color-mapped, true-color, grayscale) and their RLE forms 9 / 10 / 11,
       8 / 15 / 16 / 24 / 32-bit pixels, either vertical origin
Not supported (raises ValueError): RLE-compressed BMP, embedded JPEG / PNG BMP, right-to-left TGA.

Alpha: the PNG is RGBA only when the image has a real alpha channel that is not fully opaque.
A 32-bit BMP whose alpha bytes are all 0 is treated as opaque (many tools write 0 there).

Usage:
  python scripts/content/bmp_tga_to_png.py <input.bmp|input.tga> <output.png>
"""

import struct
import sys
import typing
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


def _interleave(red, green, blue, alpha):
    row = bytearray(len(red) * 4)
    row[0::4], row[1::4], row[2::4], row[3::4] = red, green, blue, alpha
    return row


def _swap_bgr_row(row, width):
    """A row of 24-bit BGR or 32-bit BGRA pixels as RGBA."""
    size = len(row) // width
    alpha = row[3::4] if size == 4 else b"\xff" * width
    return _interleave(row[2::size], row[1::size], row[0::size], alpha)


def _bottom_up(rows, top_down):
    return rows if top_down else rows[::-1]


class BmpHeader(typing.NamedTuple):
    width: int
    height: int
    top_down: bool
    bits_per_pixel: int
    has_masks: bool  # the file names the bits of each color
    colors_used: int
    palette_entry_size: int
    header_end: int
    pixel_offset: int


BMP_BGRA_MASKS = (0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)
BMP_555_MASKS = (0x7C00, 0x03E0, 0x001F, 0)


def _read_bmp_header(data):
    if data[:2] != b"BM":
        raise ValueError("not a BMP file")
    pixel_offset, header_size = struct.unpack_from("<II", data, 10)
    if header_size == 12:  # BITMAPCOREHEADER
        width, height, _, bits_per_pixel = struct.unpack_from("<HhHH", data, 18)
        compression, colors_used, palette_entry_size = 0, 0, 3
    else:
        width, height, _, bits_per_pixel, compression = struct.unpack_from("<iiHHI", data, 18)
        colors_used = struct.unpack_from("<I", data, 46)[0]
        palette_entry_size = 4
    if compression not in (0, 3, 6):
        raise ValueError(f"unsupported BMP compression {compression}")
    if width <= 0 or height == 0:
        raise ValueError("empty BMP")
    return BmpHeader(
        width=width,
        height=abs(height),
        top_down=height < 0,
        bits_per_pixel=bits_per_pixel,
        has_masks=compression != 0,
        colors_used=colors_used,
        palette_entry_size=palette_entry_size,
        header_end=14 + header_size,
        pixel_offset=pixel_offset,
    )


def _read_bmp_masks(data, header):
    """The bits of red, green, blue and alpha in a 16 or 32-bit pixel; an alpha mask of 0 is an opaque image."""
    if not header.has_masks:
        return BMP_555_MASKS if header.bits_per_pixel == 16 else BMP_BGRA_MASKS
    masks_offset = 54  # after a 40-byte header, or the next fields of a longer one
    if header.header_end >= 14 + 56:
        return struct.unpack_from("<IIII", data, masks_offset)
    return (*struct.unpack_from("<III", data, masks_offset), 0)


def _read_bmp_palette(data, header):
    """The palette as RGBA colors."""
    colors = []
    for index in range(header.colors_used or (1 << header.bits_per_pixel)):
        blue, green, red = data[header.header_end + index * header.palette_entry_size :][:3]
        colors.append((red, green, blue, 255))
    return colors


def _decode_masked_row(row, width, pixel_size, masks):
    fields = [_mask_shift(mask) for mask in masks]
    out = bytearray()
    for x in range(width):
        value = int.from_bytes(row[x * pixel_size : (x + 1) * pixel_size], "little")
        for shift, bits in fields:
            out.append(_expand_bits((value >> shift) & ((1 << bits) - 1), bits) if bits else 255)
    return out


def _decode_indexed_row(row, width, bits_per_pixel, palette):
    pixels_per_byte = 8 // bits_per_pixel
    index_mask = (1 << bits_per_pixel) - 1
    out = bytearray()
    for x in range(width):
        shift = 8 - bits_per_pixel * (x % pixels_per_byte + 1)
        index = (row[x // pixels_per_byte] >> shift) & index_mask
        out += bytes(palette[index] if index < len(palette) else (0, 0, 0, 255))
    return out


def decode_bmp(data):
    header = _read_bmp_header(data)
    width, bits = header.width, header.bits_per_pixel
    has_alpha = False
    if bits in (16, 32):
        masks = _read_bmp_masks(data, header)
        has_alpha = masks[3] != 0

        def decode_row(row):
            if bits == 32 and masks == BMP_BGRA_MASKS:
                return _swap_bgr_row(row, width)
            return _decode_masked_row(row, width, bits // 8, masks)

    elif bits == 24:

        def decode_row(row):
            return _swap_bgr_row(row, width)

    elif bits in (1, 4, 8):
        palette = _read_bmp_palette(data, header)

        def decode_row(row):
            return _decode_indexed_row(row, width, bits, palette)

    else:
        raise ValueError(f"unsupported BMP bit depth {bits}")

    stride = ((width * bits + 31) // 32) * 4
    row_size = (width * bits + 7) // 8
    stored_rows = [data[header.pixel_offset + y * stride :][:row_size] for y in range(header.height)]
    if len(stored_rows[-1]) < row_size:
        raise ValueError("truncated BMP")
    rows = [decode_row(row) for row in _bottom_up(stored_rows, header.top_down)]
    return _finish(width, header.height, rows, has_alpha, zero_alpha_means_opaque=True)


TGA_INDEXED, TGA_TRUE_COLOR, TGA_GRAY, TGA_RLE_BIT = 1, 2, 3, 8


class TgaHeader(typing.NamedTuple):
    id_length: int
    has_palette: int
    image_type: int
    palette_first: int
    palette_length: int
    palette_bits: int
    x_origin: int
    y_origin: int
    width: int
    height: int
    bits_per_pixel: int
    descriptor: int

    @property
    def base_type(self):
        return self.image_type & ~TGA_RLE_BIT

    @property
    def alpha_bits(self):
        return self.descriptor & 0x0F

    @property
    def top_down(self):
        return bool(self.descriptor & 0x20)


def _read_tga_header(data):
    if len(data) < 18:
        raise ValueError("not a TGA file")
    header = TgaHeader(*struct.unpack_from("<BBBHHBHHHHBB", data, 0))
    if header.base_type not in (TGA_INDEXED, TGA_TRUE_COLOR, TGA_GRAY):
        raise ValueError(f"unsupported TGA image type {header.image_type}")
    if header.descriptor & 0x10:
        raise ValueError("right-to-left TGA is not supported")
    if header.width == 0 or header.height == 0:
        raise ValueError("empty TGA")
    return header


def _tga_color(raw, bits):
    """raw little-endian pixel bytes -> (r, g, b, a)."""
    if bits == 8:
        return raw[0], raw[0], raw[0], 255
    if bits in (15, 16):
        value = raw[0] | (raw[1] << 8)
        alpha = 255 if bits == 15 or (value & 0x8000) else 0
        red, green, blue = (_expand_bits((value >> shift) & 31, 5) for shift in (10, 5, 0))
        return red, green, blue, alpha
    if bits == 24:
        return raw[2], raw[1], raw[0], 255
    if bits == 32:
        return raw[2], raw[1], raw[0], raw[3]
    raise ValueError(f"unsupported TGA pixel depth {bits}")


def _read_tga_pixels(data, offset, size, pixel_size, is_run_length_encoded):
    """size bytes of pixels, unpacked."""
    if not is_run_length_encoded:
        pixels = data[offset : offset + size]
    else:
        pixels = bytearray()
        while len(pixels) < size:
            packet = data[offset]
            count = (packet & 0x7F) + 1
            offset += 1
            if packet & 0x80:  # one pixel, repeated
                pixels += data[offset : offset + pixel_size] * count
                offset += pixel_size
            else:
                pixels += data[offset : offset + count * pixel_size]
                offset += count * pixel_size
        pixels = bytes(pixels[:size])
    if len(pixels) < size:
        raise ValueError("truncated TGA")
    return pixels


def decode_tga(data):
    header = _read_tga_header(data)
    width, bits = header.width, header.bits_per_pixel
    offset = 18 + header.id_length
    palette = None
    if header.has_palette == 1:
        entry_size = (header.palette_bits + 7) // 8
        palette = [
            _tga_color(data[offset + index * entry_size :][:entry_size], header.palette_bits)
            for index in range(header.palette_length)
        ]
        offset += header.palette_length * entry_size

    pixel_size = (bits + 7) // 8
    row_size = width * pixel_size
    is_run_length_encoded = bool(header.image_type & TGA_RLE_BIT)
    pixels = _read_tga_pixels(data, offset, row_size * header.height, pixel_size, is_run_length_encoded)

    def decode_pixel(pixel):
        if palette is None:
            return _tga_color(pixel, 15 if bits == 16 and not header.alpha_bits else bits)
        index = int.from_bytes(pixel, "little") - header.palette_first
        return palette[index] if 0 <= index < len(palette) else (0, 0, 0, 255)

    def decode_row(row):
        if header.base_type == TGA_TRUE_COLOR and bits in (24, 32):
            return _swap_bgr_row(row, width)
        if header.base_type == TGA_GRAY and bits == 8:
            return _interleave(row, row, row, b"\xff" * width)
        out = bytearray()
        for x in range(width):
            out += bytes(decode_pixel(row[x * pixel_size : (x + 1) * pixel_size]))
        return out

    color_bits = header.palette_bits if palette is not None else bits
    may_have_alpha = palette is not None or header.base_type == TGA_TRUE_COLOR
    has_alpha = may_have_alpha and (color_bits == 32 or (color_bits == 16 and header.alpha_bits > 0))
    stored_rows = [pixels[y * row_size : (y + 1) * row_size] for y in range(header.height)]
    rows = [decode_row(row) for row in _bottom_up(stored_rows, header.top_down)]
    return _finish(width, header.height, rows, has_alpha, zero_alpha_means_opaque=False)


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
