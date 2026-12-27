#!/usr/bin/env python3
"""Checks the style of .slang files, which have no formatter: file names in PascalCase, lines of 120 characters at most,
and spelled-out words in names (AGENTS.md rule `names`). The list of banned abbreviations here is also the one of
scripts/check/check_python_names.py. Run by scripts/check/format_code.py; standard library only.

    python3 -B scripts/check/check_slang.py -- <files...>
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
FILE_NAME_PATTERN = re.compile(r"^[A-Z][A-Za-z0-9]*\.slang$")
LINE_LIMIT = 120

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

EXTERNAL_NAMES: frozenset[str] = frozenset({"Init", "GatherCmp", "SampleCmpLevelZero", "RayDesc", "RelWithDebInfo"})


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

# Strip comments and string/char literals in one pass so comment markers inside strings are ignored.
NON_CODE_PATTERN = re.compile(
    r'"(?:[^"\\\n]|\\.)*"'
    r"|'(?:[^'\\\n]|\\.)+'"
    r"|//[^\n]*"
    r"|/\*(?:[^*]|\*+[^*/])*\*+/"
)
IDENTIFIER_PATTERN = re.compile(r"\b[A-Z][A-Za-z0-9_]*\b")
WHOLE_WORD_PATTERN = re.compile(r"(?:Vec|Mat)[2-4]+|Rec(?:709|2020)")
BANNED_PART_PATTERN = re.compile(
    r"(?:^|(?<=[a-z0-9_]))(" + "|".join(re.escape(word) for word in BANNED_WORDS) + r")(?=$|[A-Z0-9_])"
)


def find_abbreviations(source: str) -> list[str]:
    """One line for each banned abbreviation in the names of a source text."""
    code = NON_CODE_PATTERN.sub(" ", source)
    errors: list[str] = []
    seen_identifiers: set[str] = set()
    for identifier in IDENTIFIER_PATTERN.findall(code):
        if identifier in seen_identifiers:
            continue
        seen_identifiers.add(identifier)
        if identifier in EXTERNAL_NAMES or "MatCap" in identifier:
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
                errors.append(f"{identifier} (write {guidance} instead of {canonical_word})")
            else:
                errors.append(
                    f"{identifier} (banned abbreviation {canonical_word}; spell out the full word matching its meaning)"
                )
    return errors


def check_file(file: str) -> list[str]:
    source = (REPO_ROOT / file).read_text(encoding="utf-8")
    errors = [
        f"{file}:{number}: {len(line)} characters, {LINE_LIMIT} at most: wrap it by hand"
        for number, line in enumerate(source.splitlines(), start=1)
        if len(line) > LINE_LIMIT
    ]
    if not FILE_NAME_PATTERN.match(Path(file).name):
        errors.append(f"{file}: name the file in PascalCase")
    return errors + [f"{file}: {error}" for error in find_abbreviations(source)]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("files", nargs="+")
    errors = [error for file in parser.parse_args().files for error in check_file(file)]
    if errors:
        print("\n".join(errors), file=sys.stderr)
        print("A name of a foreign API keeps its spelling: add it to EXTERNAL_NAMES in this script.", file=sys.stderr)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
