"""Prints how many symbols a Windows DLL exports; the format has room for 65,535."""

import struct
import sys
from pathlib import Path


def count_exports(data: bytes) -> int:
    header = struct.unpack_from("<I", data, 0x3C)[0]
    sections, optional_size = struct.unpack_from("<H12xH", data, header + 6)
    optional = header + 24
    export_table = struct.unpack_from("<I", data, optional + 112)[0]
    for index in range(sections):
        size, address, _, offset = struct.unpack_from("<IIII", data, optional + optional_size + 40 * index + 8)
        if address <= export_table < address + size:
            return struct.unpack_from("<I", data, export_table - address + offset + 20)[0]
    return 0


for name in sys.argv[1:]:
    path = Path(name)
    content = path.read_bytes()
    print(f"{path.name}: {count_exports(content)} exports, {len(content) / 1e6:.1f} MB")
