#!/usr/bin/env python3
"""Makes what an installed engine needs to build games with code of their own: rust/ and sdk/, to lie beside `plana`.

    PLANA_ENGINE_BUILD=0.2.1 cargo build --locked --release
    PLANA_ENGINE_BUILD=0.2.1 python3 -B scripts/release/make_code_tools.py --output <folder> [--runtime <folder>]

rust/ is the compiler that built the engine. sdk/ holds the metadata of the engine's crates, which a game is compiled
against, while the code itself lies in the engine library beside `plana`. On Windows the import library of that one goes
beside it too, and sdk/ also holds what else a game is linked with, so that nobody needs Visual Studio; --runtime names
the folder of Microsoft's redistributable C++ DLLs, and making it needs clang and the LLVM tools.
"""

import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
START_CODE = Path(__file__).resolve().parent / "link_libraries"
WINDOWS = sys.platform == "win32"
EXE = ".exe" if WINDOWS else ""
ENGINE_LIBRARY = "plana_dylib"
EMPTY_LIBRARY = b"!<arch>\n"
SYSTEM_LIBRARIES = {
    "ucrt": "ucrtbase.dll",
    "vcruntime": "vcruntime140.dll",
    **{
        name: f"{name}.dll"
        for name in """
            advapi32 bcrypt dbghelp dinput8 gdi32 imm32 kernel32 ntdll ole32 oleaut32 setupapi shell32 user32 userenv
            version winmm ws2_32
        """.split()
    },
}
WAIT_FUNCTIONS = ["WaitOnAddress", "WakeByAddressAll", "WakeByAddressSingle"]
# The start code has its own (link_libraries/startup.c).
IN_START_CODE = {"atexit", "DllMain", "??_7type_info@@6B@"}
# Named by SDL. What the engine uses of them is in its library.
UNUSED_LIBRARIES = ["uuid", "legacy_stdio_definitions"]


def run_for_json(command: list[str]) -> list[dict]:
    done = subprocess.run(command, cwd=REPO_ROOT, check=True, stdout=subprocess.PIPE, encoding="utf-8")
    return [json.loads(line) for line in done.stdout.splitlines() if line.startswith("{")]


def is_macro(target: dict) -> bool:
    return "proc-macro" in target["kind"]


def find_crates_of_games(metadata: dict) -> tuple[set[str], set[str]]:
    """The names of the crates that a game may use, and the ids of all packages that these need when they run.

    A game may use what the engine library is made of.
    """
    packages = {package["id"]: package for package in metadata["packages"]}
    nodes = {node["id"]: node for node in metadata["resolve"]["nodes"]}
    [engine] = [id for id, package in packages.items() if package["name"] == ENGINE_LIBRARY]

    def dependencies(package: str) -> list[str]:
        needed = [item for item in nodes[package]["deps"] if any(kind["kind"] is None for kind in item["dep_kinds"])]
        return [item["pkg"] for item in needed]

    named = {packages[id]["name"] for id in [engine, *dependencies(engine)]}
    waiting = [engine]
    found: set[str] = set()
    while waiting:
        package = waiting.pop()
        if package in found:
            continue
        found.add(package)
        # What a macro needs is in its library.
        if not any(is_macro(target) for target in packages[package]["targets"]):
            waiting += dependencies(package)
    return named, found


def copy_native_libraries(message: dict, output: Path) -> None:
    """The link of a game names the C libraries of the engine's crates, although it finds all in the engine library.

    So an empty one is enough, but for the import libraries of Windows.
    """
    folders = [Path(path.split("=", 1)[-1]) for path in message["linked_paths"]]
    if "windows_x86_64_msvc" in message["package_id"]:
        for file in [file for folder in folders for file in folder.glob("*.lib")]:
            shutil.copy2(file, output / file.name)
        return
    for name in [f"{name.split('=')[-1]}.lib" for name in message["linked_libs"]]:
        if any((folder / name).is_file() for folder in folders):
            (output / name).write_bytes(EMPTY_LIBRARY)


def needed_files(message: dict) -> list[Path]:
    """Those of one crate that a compiler reads which compiles a game."""
    if is_macro(message["target"]):
        endings = {".so", ".dll"}
    else:
        endings = {".rmeta"}
    return [file for file in map(Path, message["filenames"]) if file.suffix in endings]


def make_sdk(output: Path, profile: str) -> None:
    """The library of the engine is not copied, as it lies beside `plana`: only its import library is."""
    metadata = run_for_json(["cargo", "metadata", "--locked", "--format-version", "1"])[0]
    named, needed = find_crates_of_games(metadata)
    native = output / "native"
    native.mkdir(parents=True)
    externs = {}
    # Nothing is built again; cargo tells which files the build made.
    for message in run_for_json(["cargo", "build", "--locked", "--profile", profile, "--message-format", "json"]):
        if message["reason"] == "build-script-executed" and WINDOWS:
            copy_native_libraries(message, native)
        if message["reason"] != "compiler-artifact" or message["package_id"] not in needed:
            continue
        kinds = set(message["target"]["kind"])
        if not kinds & {"lib", "rlib", "dylib", "proc-macro"}:
            continue
        name = message["target"]["name"]
        if name == ENGINE_LIBRARY:
            files = [Path(file) for file in message["filenames"]]
            externs[name] = next(f"../{file.name}" for file in files if file.suffix in {".so", ".dll"})
            for file in [file for file in files if file.suffix == ".lib"]:
                shutil.copy2(file, output.parent / file.name)
            continue
        [file] = needed_files(message)
        shutil.copy2(file, output / file.name)
        if name in named:
            externs[name] = file.name
    if missing := named - set(externs):
        raise ValueError(f"cargo made nothing of {', '.join(sorted(missing))}")
    lines = [f"{name}={file}\n" for name, file in sorted(externs.items())]
    (output / "externs.txt").write_text("".join(lines), encoding="utf-8", newline="\n")
    flags = []
    if WINDOWS:
        make_link_libraries(native)
        flags = ["-Clinker=rust-lld", "-Lnative={engine}\\sdk\\native"]
    (output / "flags.txt").write_text("".join(f"{flag}\n" for flag in flags), encoding="utf-8", newline="\n")


def exported_names(library: Path) -> list[str]:
    """Read from the export table of a 64-bit DLL."""
    data = library.read_bytes()
    header = struct.unpack_from("<I", data, 0x3C)[0]
    section_count, options_size = (struct.unpack_from("<H", data, header + place)[0] for place in (6, 20))
    sections = [
        struct.unpack_from("<IIII", data, header + 24 + options_size + 40 * number + 8)
        for number in range(section_count)
    ]

    def place_of(address: int) -> int:
        for size, start, size_in_file, place in sections:
            if start <= address < start + max(size, size_in_file):
                return address - start + place
        raise ValueError(f"{library}: address {address:#x} lies in no section")

    def number_at(place: int) -> int:
        return struct.unpack_from("<I", data, place)[0]

    table = place_of(number_at(header + 24 + 112))
    names = place_of(number_at(table + 32))
    starts = [place_of(number_at(names + 4 * index)) for index in range(number_at(table + 24))]
    return [data[start : data.index(b"\0", start)].decode("ascii") for start in starts]


def make_link_libraries(output: Path) -> None:
    """Import libraries of Windows' DLLs, which only say what each DLL has, and the code that starts a library."""
    system = Path(os.environ["SystemRoot"]) / "System32"
    llvm = Path(os.environ.get("LLVM_PATH", "C:/Program Files/LLVM")) / "bin"
    libraries = {name: (file, exported_names(system / file)) for name, file in SYSTEM_LIBRARIES.items()}
    libraries["synchronization"] = ("api-ms-win-core-synch-l1-2-0.dll", WAIT_FUNCTIONS)
    for name in UNUSED_LIBRARIES:
        (output / f"{name}.lib").write_bytes(EMPTY_LIBRARY)
    with tempfile.TemporaryDirectory() as folder:
        work = Path(folder)
        sources = sorted(START_CODE.glob("*.c"))
        compile_c = [llvm / "clang", "--target=x86_64-pc-windows-msvc", "-O2", "-Wall", "-c"]
        subprocess.run([*compile_c, *sources], cwd=work, check=True)
        objects = [f"{source.stem}.o" for source in sources]
        subprocess.run([llvm / "llvm-lib", f"-out:{output / 'msvcrt.lib'}", *objects], cwd=work, check=True)
        for name, (library, exports) in libraries.items():
            lines = [f"LIBRARY {library}", "EXPORTS", *(export for export in exports if export not in IN_START_CODE)]
            exports_file = work / f"{name}.def"
            exports_file.write_text("\n".join(lines) + "\n", encoding="ascii")
            make_library = [llvm / "llvm-dlltool", "-m", "i386:x86-64", "-d", exports_file]
            subprocess.run([*make_library, "-l", output / f"{name}.lib"], check=True)


def copy_compiler(output: Path, runtime: Path | None) -> None:
    """rustc, cargo, the linker and the standard library, with their licenses, as rustup installed them."""

    def ask(*question: str) -> str:
        return subprocess.run(["rustc", *question], cwd=REPO_ROOT, check=True, capture_output=True, text=True).stdout

    installed = Path(ask("--print", "sysroot").strip())
    target = next(line.split(": ")[1] for line in ask("--version", "--verbose").splitlines() if line.startswith("host"))
    programs = installed / "bin"
    libraries = [*programs.glob("*.dll"), *(installed / "lib").glob("*.so*")]
    files = [programs / f"rustc{EXE}", programs / f"cargo{EXE}", *libraries]
    files += [file for file in (installed / "lib" / "rustlib" / target).rglob("*") if file.is_file()]
    files += [file for file in (installed / "share" / "doc").rglob("LICENSE*") if file.is_file()]
    files += [file for file in (installed / "share" / "doc").rglob("COPYRIGHT*") if file.is_file()]
    for file in files:
        copy = output / file.relative_to(installed)
        copy.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(file, copy)
    if runtime:
        for file in runtime.glob("vcruntime140*.dll"):
            shutil.copy2(file, output / "bin" / file.name)


def make_code_tools(output: Path, profile: str, runtime: Path | None) -> None:
    for name in ["rust", "sdk"]:
        shutil.rmtree(output / name, ignore_errors=True)
    make_sdk(output / "sdk", profile)
    copy_compiler(output / "rust", runtime)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", type=Path, required=True, help="folder that gets rust/ and sdk/")
    parser.add_argument("--profile", default="release", help="how the engine was built")
    parser.add_argument("--runtime", type=Path, help="folder of the redistributable Visual C++ DLLs")
    arguments = parser.parse_args()
    if arguments.profile == "release" and not os.environ.get("PLANA_ENGINE_BUILD"):
        # Without it a game library that was built for another engine would be loaded, and crash.
        print("make_code_tools: PLANA_ENGINE_BUILD has to name the build of the engine", file=sys.stderr)
        return 1
    output = arguments.output.resolve()
    try:
        make_code_tools(output, arguments.profile, arguments.runtime)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"make_code_tools: {error}", file=sys.stderr)
        return 1
    for name in ["rust", "sdk"]:
        files = [file for file in (output / name).rglob("*") if file.is_file()]
        print(f"{output / name}: {len(files)} files, {sum(file.stat().st_size for file in files) / 1e6:.0f} MB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
