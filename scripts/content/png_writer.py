"""PNG files from raw 8-bit pixels, for the content scripts. Standard library only."""

import struct
import zlib

RGB = 2
RGBA = 6


def encode_png(width, height, pixels, compression_level=9):
    """pixels: rows from top to bottom, 3 (RGB) or 4 (RGBA) bytes a pixel."""
    row_bytes = len(pixels) // height
    color_type = RGBA if row_bytes == width * 4 else RGB
    rows = bytearray()
    for row in range(height):
        rows.append(0)  # filter: none
        rows += pixels[row * row_bytes : (row + 1) * row_bytes]

    def chunk(kind, payload):
        body = kind + payload
        return struct.pack(">I", len(payload)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(bytes(rows), compression_level))
        + chunk(b"IEND", b"")
    )


def write_png(path, width, height, pixels):
    with open(path, "wb") as handle:
        handle.write(encode_png(width, height, pixels))
