#!/usr/bin/env python3
"""Enforces PlanaEngine C++ and Slang code style (CTest `plana_coding_style_check`):
- PascalCase file names with `.h`, `.cpp`, or `.slang` extension.
- Slang line length limit (120 characters; clang-format does not format `.slang`).
- Axis directions written as `core::Axis` in engine, tool and game C++ (AGENTS.md rule `axis-convention`), never a
  unit-vector literal such as `Vec3{0.0f, 1.0f, 0.0f}`.
- Spelled-out words in C++ and Slang identifiers (AGENTS.md rule `names`), sharing `BANNED_ABBREVIATIONS`
  and `EXTERNAL_NAMES` with `scripts/check/check_python_names.py`.
- Optional clang-format compliance when `--clang-format` and `--clang-format-major` are supplied.

Architecture rules (header isolation, prefixes, inheritance) live in `cmake/CheckArchitecture.cmake`.
Standard library only.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys

CODE_ROOTS = ("engine", "tools", "games", "tests")
CODE_EXTENSIONS = frozenset({".h", ".hpp", ".cpp", ".cc", ".cxx"})
SLANG_ROOT = "engine"
SLANG_EXTENSION = ".slang"

PASCAL_CODE_NAME_PATTERN = re.compile(r"^[A-Z][A-Za-z0-9]*\.(h|cpp)$")
PASCAL_SLANG_NAME_PATTERN = re.compile(r"^[A-Z][A-Za-z0-9]*\.slang$")
SLANG_LINE_LIMIT = 120

# Entries are either a bare banned word ("Opt") or "Word|Guidance" when the engine has one fixed convention
# (unit suffixes, Description vs Descriptor). General words intentionally omit a replacement guess so agents spell
# out the word that fits the variable's actual meaning instead of copying a hint blindly.
BANNED_ABBREVIATIONS: tuple[str, ...] = (
    "Abs",
    "Acc",
    "Accel",
    "Accum",
    "Addr",
    "Alloc",
    "Ang",
    "Anim",
    "Aniso",
    "Arb",
    "Arr",
    "Att",
    "Atten",
    "Attr",
    "Attrs",
    "Atts",
    "Aux",
    "Avail",
    "Avg",
    "Bp",
    "Btn",
    "Buf",
    "Cam",
    "Canon",
    "Cb",
    "Cfg",
    "Chan",
    "Char",
    "Clav",
    "Cmd",
    "Cmds",
    "Cmp",
    "Cnt",
    "Coeff",
    "Comp",
    "Comps",
    "Coord",
    "Ctx",
    "Cur",
    "Curr",
    "Cv",
    "Dbg",
    "Decel",
    "Def",
    "Dep",
    "Desc|Description (Descriptor for GPU descriptors)",
    "Dest",
    "Det",
    "Dim",
    "Dims",
    "Dir",
    "Disp",
    "Dist",
    "Dst",
    "Dt|DeltaSec",
    "Dup",
    "Dur",
    "Elem",
    "Ent",
    "Env",
    "Ep",
    "Err",
    "Est",
    "Eval",
    "Evt",
    "Exp",
    "Expr",
    "Ext",
    "Exts",
    "Feat",
    "Flt",
    "Fmt",
    "Fn",
    "Frac",
    "Func",
    "Funcs",
    "Fwd",
    "Grp",
    "Hi",
    "Horiz",
    "Ibm",
    "Ibms",
    "Idx",
    "Iface",
    "Img",
    "Imp",
    "Ind",
    "Init",
    "Inst",
    "Inv",
    "Iter",
    "Jnt",
    "Lat",
    "Len",
    "Lin",
    "Lo",
    "Loc",
    "Mag",
    "Mat",
    "Mats",
    "Mem",
    "Millis|Ms (unit suffix)",
    "Milliseconds|Ms (unit suffix)",
    "Mod",
    "Msg",
    "Mul",
    "Mut",
    "Nanos|Ns (unit suffix)",
    "Nav",
    "Neg",
    "Norm",
    "Nrm",
    "Obj",
    "Occ",
    "Opt",
    "Opts",
    "Orig",
    "Ortho",
    "Perf",
    "Perp",
    "Phys",
    "Pix",
    "Pos",
    "Pref",
    "Prep",
    "Prev",
    "Prim",
    "Proc",
    "Prof",
    "Pt",
    "Rag",
    "Rb",
    "Rec",
    "Recv",
    "Rel",
    "Rem",
    "Ren",
    "Req",
    "Res",
    "Resp",
    "Rg",
    "Rng",
    "Rot",
    "Rw",
    "Samp",
    "Scl",
    "Seconds|Sec (unit suffix)",
    "Seg",
    "Segs",
    "Sel",
    "Sem",
    "Sep",
    "Seq",
    "Skel",
    "Sock",
    "Spec",
    "Sph",
    "Sq",
    "Src",
    "Str",
    "Susp",
    "Sys",
    "Tan|Tangent for a tangent vector, or name the ratio for tan() of an angle (HalfFovSlope)",
    "Tbl",
    "Tel",
    "Temp",
    "Tex",
    "Tgt",
    "Thresh",
    "Tls",
    "Tmp",
    "Topo",
    "Trans",
    "Tri",
    "Tris",
    "Txt",
    "Uni",
    "Unres",
    "Util",
    "Utils",
    "Val",
    "Vals",
    "Vec",
    "Vecs",
    "Veh",
    "Vehs",
    "Vel",
    "Vert",
    "Verts",
    "Vis",
    "Vol",
    "Vtx",
    "Wgt",
)

EXTERNAL_NAMES: frozenset[str] = frozenset(
    {
        "CalculateConstraintIndexToBodyIdxPair",
        "Init",
        "LengthSq",
        "TempAllocator",
        "TempAllocatorImpl",
        "TempAllocatorImplWithMallocFallback",  # Jolt
        "SampleCmpLevelZero",  # Slang texture method
        "RayDesc",  # Slang ray query ray
        "SessionDesc",
        "TargetDesc",
        "SlangGlobalSessionDesc",  # Slang
        "TracyCZoneCtx",  # Tracy
        "DetourNavMesh",
        "DetourNavMeshBuilder",
        "DetourNavMeshQuery",  # Recast/Detour headers
        "YGNodeHasMeasureFunc",
        "YGNodeSetMeasureFunc",  # Yoga
        "FT_Init_FreeType",  # FreeType
        "MultiByteToWideChar",
        "WideCharToMultiByte",
        "InitializeProcThreadAttributeList",
        "UpdateProcThreadAttribute",
        "GetProcAddress",
        "DeleteProcThreadAttributeList",
        "CoTaskMemFree",
        "DefWindowProcW",
        "GetDesc1",
        "SetWindowPos",
        "SHCreateMemStream",
        "ShlObj",
        "ShObjIdl",
        "WinSock2",  # Win32
        "DbgHelp",
        "WinDbg",
        "SymFromAddr",
        "SymGetLineFromAddr64",
        "MaxNameLen",
        "AddrPC",
        "AddrFrame",
        "AddrStack",
        "AddrModeFlat",  # Win32 debug help library (platform/src/CrashHandler.cpp)
        "RelWithDebInfo",  # CMake build type
        "UniVRM",  # VRM's Unity importer
    }
)


def parse_banned_abbreviations() -> dict[str, tuple[str, str | None]]:
    """Returns {lower_word: (canonical_word, guidance_or_none)}."""
    table: dict[str, tuple[str, str | None]] = {}
    for entry in BANNED_ABBREVIATIONS:
        if "|" in entry:
            word, guidance = entry.split("|", 1)
        else:
            word, guidance = entry, None
        table[word.lower()] = (word, guidance)
    return table


BANNED_BY_LOWER = parse_banned_abbreviations()
BANNED_WORDS = tuple(word for word, _ in BANNED_BY_LOWER.values())

RAW_STRING_OPEN_PATTERN = re.compile(r'(^|[^A-Za-z0-9_])R"([A-Za-z0-9_]*)\(')
# Strip comments and string/char literals in one pass so comment markers inside strings are ignored.
NON_CODE_PATTERN = re.compile(
    r'"(?:[^"\\\n]|\\.)*"'
    r"|'(?:[^'\\\n]|\\.)+'"
    r"|//[^\n]*"
    r"|/\*(?:[^*]|\*+[^*/])*\*+/"
)
IDENTIFIER_PATTERN = re.compile(r"\b[A-Z][A-Za-z0-9_]*\b")
IGNORED_PREFIX_PATTERN = re.compile(r"^(?:SDL_|VkDebugUtils|VK_|VMA_)")
WHOLE_WORD_PATTERN = re.compile(r"(?:Vec|Mat)[2-4]+|Rec(?:709|2020)")
BANNED_PART_PATTERN = re.compile(
    r"(?:^|(?<=[a-z0-9_]))(" + "|".join(re.escape(word) for word in BANNED_WORDS) + r")(?=$|[A-Z0-9_])"
)


def strip_comments_and_strings(source: str) -> str:
    """Removes C++/Slang raw strings, string/char literals and comments from `source`."""
    chunks: list[str] = []
    position = 0
    while True:
        match = RAW_STRING_OPEN_PATTERN.search(source, position)
        if match is None:
            chunks.append(source[position:])
            break
        delimiter = match.group(2)
        body_start = match.end()
        closing = f'){delimiter}"'
        close_start = source.find(closing, body_start)
        if close_start == -1:
            chunks.append(source[position:])
            break
        chunks.append(source[position:body_start])
        chunks.append('")')
        position = close_start + len(closing)
    without_raw = "".join(chunks)
    return NON_CODE_PATTERN.sub(" ", without_raw)


def find_abbreviation_errors(relative_path: str, source: str) -> list[str]:
    """Returns formatted error lines for banned abbreviations in one C++ or Slang file."""
    code = strip_comments_and_strings(source)
    errors: list[str] = []
    seen_identifiers: set[str] = set()
    for identifier in IDENTIFIER_PATTERN.findall(code):
        if identifier in seen_identifiers:
            continue
        seen_identifiers.add(identifier)
        if identifier in EXTERNAL_NAMES or "MatCap" in identifier or IGNORED_PREFIX_PATTERN.match(identifier):
            continue
        checked_name = WHOLE_WORD_PATTERN.sub("_", identifier)
        reported_words: set[str] = set()
        for match in BANNED_PART_PATTERN.finditer(checked_name):
            word = match.group(1)
            if word in reported_words:
                continue
            reported_words.add(word)
            canonical_word, guidance = BANNED_BY_LOWER[word.lower()]
            if guidance is not None:
                errors.append(f"  - {relative_path}: {identifier} (write {guidance} instead of {canonical_word})")
            else:
                errors.append(
                    f"  - {relative_path}: {identifier} (banned abbreviation {canonical_word}; "
                    "spell out the full word matching its meaning)"
                )
    return errors


# A Vec3 literal with one component +-1 and the others 0, the way an axis gets hard-coded. A declared name ending in
# the meters suffix (`PivotOffsetM`) is a distance, not a direction.
VECTOR_LITERAL_PATTERN = re.compile(r"\b(?:Vec3|vec3)(?:\s+(\w+))?\s*[{(]\s*([^,(){}]+),([^,(){}]+),([^,(){}]+)[})]")
NUMBER_PATTERN = re.compile(r"^\s*([+-]?)\s*(\d+(?:\.\d*)?)f?\s*$")
AXIS_LITERAL_ROOTS = ("engine/", "tools/", "games/")
# Where core::Axis itself is defined.
AXIS_DEFINITION_FILE = "engine/core/include/plana/core/Math.h"


def is_unit_axis(components: tuple[str, ...]) -> bool:
    """Whether three literal components are one axis: a single +-1 and two zeros."""
    values: list[float] = []
    for component in components:
        number = NUMBER_PATTERN.match(component)
        if number is None:
            return False
        values.append(float(number.group(2)))
    return sorted(values) == [0.0, 0.0, 1.0]


def find_axis_literal_errors(relative_path: str, source: str) -> list[str]:
    """Returns formatted error lines for unit-vector axis literals in one engine, tool or game C++ file."""
    if not relative_path.startswith(AXIS_LITERAL_ROOTS) or relative_path == AXIS_DEFINITION_FILE:
        return []
    errors: list[str] = []
    code = strip_comments_and_strings(source)
    for match in VECTOR_LITERAL_PATTERN.finditer(code):
        name = match.group(1)
        if (name is None or not name.endswith("M")) and is_unit_axis(match.groups()[1:]):
            line_number = code.count("\n", 0, match.start()) + 1
            errors.append(f"  - {relative_path}:{line_number}: {' '.join(match.group(0).split())}")
    return errors


def find_slang_line_errors(relative_path: str, source: str) -> list[str]:
    """Returns formatted error lines for Slang lines exceeding `SLANG_LINE_LIMIT` characters."""
    errors: list[str] = []
    for line_number, line in enumerate(source.splitlines(), start=1):
        if len(line) > SLANG_LINE_LIMIT:
            errors.append(f"  - {relative_path}:{line_number} ({len(line)} characters)")
    return errors


def collect_files(source_root: str) -> tuple[list[str], list[str]]:
    """Collects (code_files, slang_files) under `source_root` as sorted absolute paths."""
    code_files: list[str] = []
    slang_files: list[str] = []
    for root_name in CODE_ROOTS:
        root_path = os.path.join(source_root, root_name)
        if not os.path.isdir(root_path):
            continue
        for current_root, _, file_names in os.walk(root_path):
            for file_name in file_names:
                _, suffix = os.path.splitext(file_name)
                full_path = os.path.join(current_root, file_name)
                if suffix in CODE_EXTENSIONS:
                    code_files.append(full_path)
                elif root_name == SLANG_ROOT and suffix == SLANG_EXTENSION:
                    slang_files.append(full_path)
    code_files.sort()
    slang_files.sort()
    return code_files, slang_files


def check_clang_format(source_root: str, code_files: list[str], executable: str, required_major: str) -> bool:
    """Returns True when clang-format passes or is skipped due to a version mismatch."""
    if not executable or not os.path.exists(executable) or not code_files or not required_major:
        return True
    version_completed = subprocess.run(
        [executable, "--version"],
        capture_output=True,
        text=True,
        check=False,
    )
    version_text = version_completed.stdout.strip()
    if f"version {required_major}." not in version_text:
        print(
            f"Warning: Skipping clang-format check: {executable} is not clang-format {required_major} "
            f"({version_text}). Install clang-format 22.1.3 and reconfigure with -DPLANA_CLANG_FORMAT_EXE=<path>.",
            file=sys.stderr,
        )
        return True
    failed = False
    batch_size = 100
    for start in range(0, len(code_files), batch_size):
        batch = code_files[start : start + batch_size]
        completed = subprocess.run(
            [executable, "--dry-run", "--Werror", *batch],
            cwd=source_root,
            check=False,
        )
        if completed.returncode != 0:
            failed = True
    if failed:
        print(
            "clang-format style violation(s) detected (AGENTS.md rule `mechanical-formatting`). Run "
            "scripts/check/format.sh "
            "(or scripts/check/format.ps1); never format C++ by hand.",
            file=sys.stderr,
        )
        return False
    return True


def check_repository(
    source_root: str,
    clang_format_executable: str = "",
    clang_format_required_major: str = "",
) -> int:
    """Runs all C++ and Slang style checks on `source_root`. Returns 0 on success, 1 on failure."""
    code_files, slang_files = collect_files(source_root)
    naming_errors: list[str] = []
    slang_line_errors: list[str] = []
    abbreviation_errors: list[str] = []
    axis_errors: list[str] = []

    for file_path in code_files:
        file_name = os.path.basename(file_path)
        if not PASCAL_CODE_NAME_PATTERN.match(file_name):
            naming_errors.append(f"  - {file_path} (must use PascalCase and .h/.cpp extension)")

    for file_path in slang_files:
        file_name = os.path.basename(file_path)
        if not PASCAL_SLANG_NAME_PATTERN.match(file_name):
            naming_errors.append(f"  - {file_path} (must use PascalCase and .slang extension)")
        relative_path = os.path.relpath(file_path, source_root).replace("\\", "/")
        with open(file_path, encoding="utf-8") as handle:
            slang_text = handle.read()
        slang_line_errors.extend(find_slang_line_errors(relative_path, slang_text))
        abbreviation_errors.extend(find_abbreviation_errors(relative_path, slang_text))

    for file_path in code_files:
        relative_path = os.path.relpath(file_path, source_root).replace("\\", "/")
        with open(file_path, encoding="utf-8") as handle:
            code_text = handle.read()
        abbreviation_errors.extend(find_abbreviation_errors(relative_path, code_text))
        axis_errors.extend(find_axis_literal_errors(relative_path, code_text))

    if slang_line_errors:
        print(
            f"Slang lines longer than {SLANG_LINE_LIMIT} characters (AGENTS.md rule `mechanical-formatting`; "
            "clang-format does not format .slang, so wrap them by hand the way .clang-format wraps C++):\n"
            + "\n".join(slang_line_errors),
            file=sys.stderr,
        )
        return 1

    if naming_errors:
        print(
            "File names must be PascalCase with a .h/.cpp/.slang extension, like the type they hold (AGENTS.md rule "
            "`names`; rename the file and its includes):\n" + "\n".join(naming_errors),
            file=sys.stderr,
        )
        return 1

    if abbreviation_errors:
        print(
            "Identifiers use an abbreviation (AGENTS.md rule `names`). Spell the word out:\n"
            + "\n".join(abbreviation_errors)
            + "\nSpell out the full word that fits the variable's actual meaning and type; do not respell the short "
            "form (`Indx`). A name that belongs to a third-party API (Jolt, SDL, Slang, Vulkan, Win32, ...) must "
            "keep its spelling: add it to EXTERNAL_NAMES in scripts/check/check_style.py instead of renaming it, "
            "because some of that code (Win32) only compiles on Windows.",
            file=sys.stderr,
        )
        return 1

    if axis_errors:
        print(
            "Axis directions are hard-coded (AGENTS.md rule `axis-convention`):\n"
            + "\n".join(axis_errors)
            + "\nWrite core::Axis::Forward (-Z), core::Axis::Right (+X) or core::Axis::Up (+Y), negated for the "
            "opposite way, so the axis an entity faces stays in one place. A vector that is not a world or model axis "
            "(a tangent-space normal) gets a named constant beside core::Axis in plana/core/Math.h.",
            file=sys.stderr,
        )
        return 1

    if not check_clang_format(source_root, code_files, clang_format_executable, clang_format_required_major):
        return 1

    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Check PlanaEngine C++ and Slang coding style.")
    parser.add_argument("--source-root", required=True, help="Repository root directory.")
    parser.add_argument("--clang-format", default="", help="Path to clang-format executable.")
    parser.add_argument("--clang-format-major", default="", help="Required clang-format major version.")
    arguments = parser.parse_args(argv)
    return check_repository(arguments.source_root, arguments.clang_format, arguments.clang_format_major)


if __name__ == "__main__":
    sys.exit(main())
