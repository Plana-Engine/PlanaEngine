#!/usr/bin/env python3
"""Makes the libraries that a game is linked with on Windows, without anything of Visual Studio or the Windows SDK.

    python3 -B trials/outside_game/winlib/make_winlib.py --output <folder> [--llvm <folder of clang>]

An import library says only which names a DLL has, so these are made from the DLLs of this Windows.
"""

import argparse
import os
import struct
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SYSTEM = Path(os.environ.get("SystemRoot", "C:/Windows")) / "System32"
LIBRARIES = {
    "ucrt": "ucrtbase.dll", "vcruntime": "vcruntime140.dll", "kernel32": "kernel32.dll", "ntdll": "ntdll.dll",
    "userenv": "userenv.dll", "ws2_32": "ws2_32.dll", "dbghelp": "dbghelp.dll", "advapi32": "advapi32.dll",
    "user32": "user32.dll", "shell32": "shell32.dll", "ole32": "ole32.dll", "oleaut32": "oleaut32.dll",
    "bcrypt": "bcrypt.dll", "gdi32": "gdi32.dll", "winmm": "winmm.dll", "imm32": "imm32.dll", "version": "version.dll",
    "setupapi": "setupapi.dll", "dinput8": "dinput8.dll",
}  # fmt: skip


def exported_names(library: Path) -> list[str]:
    data = library.read_bytes()
    header = struct.unpack_from("<I", data, 0x3C)[0]
    sections, optional_size = (
        struct.unpack_from("<H", data, header + 6)[0],
        struct.unpack_from("<H", data, header + 20)[0],
    )
    table = struct.unpack_from("<I", data, header + 24 + 112)[0]

    def offset(address: int) -> int:
        for number in range(sections):
            size, start, raw_size, raw = struct.unpack_from(
                "<IIII", data, header + 24 + optional_size + 40 * number + 8
            )
            if start <= address < start + max(size, raw_size):
                return address - start + raw
        raise ValueError(f"{library}: address {address:#x} lies in no section")

    count = struct.unpack_from("<I", data, offset(table) + 24)[0]
    names = offset(struct.unpack_from("<I", data, offset(table) + 32)[0])
    found = []
    for number in range(count):
        start = offset(struct.unpack_from("<I", data, names + 4 * number)[0])
        found.append(data[start : data.index(b"\0", start)].decode("ascii"))
    return found


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--llvm", type=Path, default=Path("C:/Program Files/LLVM/bin"))
    options = parser.parse_args()
    output, llvm = options.output.resolve(), options.llvm
    output.mkdir(parents=True, exist_ok=True)
    names = {name: (library, exported_names(SYSTEM / library)) for name, library in LIBRARIES.items()}
    wait = ["WaitOnAddress", "WakeByAddressAll", "WakeByAddressSingle"]
    names["synchronization"] = ("api-ms-win-core-synch-l1-2-0.dll", wait)
    # The start code has its own (startup.c).
    own = {"atexit", "DllMain", "??_7type_info@@6B@"}
    for name in ["uuid", "legacy_stdio_definitions"]:  # named by SDL; what the engine uses of them is in its library
        (output / f"{name}.lib").write_bytes(b"!<arch>\n")
    with tempfile.TemporaryDirectory() as folder:
        work = Path(folder)
        clang = [llvm / "clang", "--target=x86_64-pc-windows-msvc", "-O2", "-Wall", "-c"]
        subprocess.run([*clang, HERE / "startup.c", HERE / "program.c"], cwd=work, check=True)
        subprocess.run(
            [llvm / "llvm-lib", f"-out:{output / 'msvcrt.lib'}", "startup.o", "program.o"], cwd=work, check=True
        )
        for name, (library, exports) in names.items():
            lines = [f"LIBRARY {library}", "EXPORTS", *(export for export in exports if export not in own)]
            (work / f"{name}.def").write_text("\n".join(lines) + "\n", encoding="ascii")
            command = [
                llvm / "llvm-dlltool",
                "-m",
                "i386:x86-64",
                "-d",
                work / f"{name}.def",
                "-l",
                output / f"{name}.lib",
            ]
            subprocess.run(command, check=True)
    size = sum(file.stat().st_size for file in output.iterdir()) / 1e6
    print(f"{output}: {len(list(output.iterdir()))} files, {size:.1f} MB")


if __name__ == "__main__":
    main()
