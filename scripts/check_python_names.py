#!/usr/bin/env python3
"""Checks that Python names spell words out (AGENTS.md rule `names`), with the same banned list the C++ and Slang check
uses: `BANNED_ABBREVIATIONS` and `EXTERNAL_NAMES` in cmake/CheckStyle.cmake are read from that file, so the list has
one home. Run by scripts/format.sh --check and scripts/format.ps1 -Check; standard library only.

    python3 -B scripts/check_python_names.py               # every tracked .py file
    python3 -B scripts/check_python_names.py -- <files...>  # only these files

Only names the file itself creates are checked: module file names, classes, functions, parameters, assigned
variables (loop, `with ... as`, `except ... as`, comprehension targets included), `self.<attribute>` assignments and
`import ... as` aliases. Names it only reads (third-party calls such as `os.path.splitext`), keyword arguments of calls,
string contents (JSON keys, command-line flags) and comments are not checked. A name is split into words at `_` and at
case changes (`foo_idx`, `FooIdx`, `FOO_IDX` all contain `idx`); `vec3`/`mat4` and `rec709` count as whole words, like
in the C++ check. Dunder names (`__init__`) are Python's own.
"""

import ast
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
STYLE_CHECK = os.path.join(ROOT, "cmake", "CheckStyle.cmake")
WORD_PATTERN = re.compile(r"[A-Z]+(?=[A-Z][a-z])|[A-Z]?[a-z]+|[A-Z]+|[0-9]+")
WHOLE_WORD_PATTERN = re.compile(r"(?i)(vec|mat)[2-4]+|rec(709|2020)")


def read_cmake_list(text, list_name):
    """Returns the quoted entries of `set(<list_name> ...)` in a CMake file, comments removed."""
    match = re.search(r"set\(" + list_name + r"\b(.*?)\n\)", text, re.DOTALL)
    if match is None:
        raise SystemExit(f"error: set({list_name} ...) not found in {STYLE_CHECK}")
    body = "\n".join(line.split("#", 1)[0] for line in match.group(1).splitlines())
    return re.findall(r'"([^"]*)"', body)


def load_rules(style_check_path=STYLE_CHECK):
    """Returns ({banned word lower case: (word, guidance_or_none)}, external names) from cmake/CheckStyle.cmake."""
    with open(style_check_path, encoding="utf-8") as handle:
        text = handle.read()
    banned = {}
    for entry in read_cmake_list(text, "BANNED_ABBREVIATIONS"):
        if "|" in entry:
            word, replacement = entry.split("|", 1)
        else:
            word, replacement = entry, None
        banned[word.lower()] = (word, replacement)
    return banned, set(read_cmake_list(text, "EXTERNAL_NAMES"))


def split_words(name):
    """`foo_idx0` -> [foo, idx, 0]; `PmxReader` -> [Pmx, Reader]; `vec3_scale` -> [scale]."""
    words = []
    for part in WHOLE_WORD_PATTERN.sub("_", name).split("_"):
        words.extend(WORD_PATTERN.findall(part))
    return words


def banned_words_in(name, banned, external_names):
    """Returns [(word as written in the list, replacement)] for each banned word in `name`."""
    if name in external_names or (name.startswith("__") and name.endswith("__")):
        return []
    hits = []
    for word in split_words(name):
        entry = banned.get(word.lower())
        if entry is not None and entry not in hits:
            hits.append(entry)
    return hits


def _target_names(node):
    """Names bound by an assignment target (`a`, `a, b`, `[a, *b]`, `self.a`)."""
    if isinstance(node, ast.Name):
        yield node.id, node.lineno
    elif isinstance(node, (ast.Tuple, ast.List)):
        for element in node.elts:
            yield from _target_names(element)
    elif isinstance(node, ast.Starred):
        yield from _target_names(node.value)
    elif isinstance(node, ast.Attribute) and isinstance(node.value, ast.Name) and node.value.id in ("self", "cls"):
        yield node.attr, node.lineno


def defined_names(tree):
    """Yields (name, line) for every name the module creates."""
    for node in ast.walk(tree):
        if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
            yield node.name, node.lineno
        if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef, ast.Lambda)):
            arguments = node.args
            for argument in arguments.posonlyargs + arguments.args + arguments.kwonlyargs:
                yield argument.arg, argument.lineno
            for argument in (arguments.vararg, arguments.kwarg):
                if argument is not None:
                    yield argument.arg, argument.lineno
        elif isinstance(node, ast.Assign):
            for target in node.targets:
                yield from _target_names(target)
        elif isinstance(node, (ast.AnnAssign, ast.AugAssign, ast.For, ast.AsyncFor, ast.comprehension)):
            yield from _target_names(node.target)
        elif isinstance(node, ast.NamedExpr):
            yield from _target_names(node.target)
        elif isinstance(node, ast.withitem) and node.optional_vars is not None:
            yield from _target_names(node.optional_vars)
        elif isinstance(node, ast.ExceptHandler) and node.name:
            yield node.name, node.lineno
        elif isinstance(node, (ast.Import, ast.ImportFrom)):
            for alias in node.names:
                if alias.asname:
                    yield alias.asname, node.lineno
        elif isinstance(node, (ast.Global, ast.Nonlocal)):
            pass
        elif isinstance(node, ast.MatchAs) and node.name:
            yield node.name, node.lineno


def check_source(path, source, banned, external_names):
    """Returns error lines for one file."""
    errors = []
    seen = set()
    module_name = os.path.splitext(os.path.basename(path))[0]
    names = [(module_name, 1)] + list(defined_names(ast.parse(source, filename=path)))
    for name, line in names:
        if name in seen:
            continue
        for word, replacement in banned_words_in(name, banned, external_names):
            seen.add(name)
            if replacement is not None:
                errors.append(f"  - {path}:{line}: {name} (write {replacement} instead of {word})")
            else:
                errors.append(
                    f"  - {path}:{line}: {name} (banned abbreviation {word}; "
                    "spell out the full word matching its meaning)"
                )
    return errors


def tracked_python_files():
    output = subprocess.run(
        ["git", "ls-files", "--", "*.py"], cwd=ROOT, check=True, capture_output=True, text=True
    ).stdout
    return [line for line in output.splitlines() if line and os.path.isfile(os.path.join(ROOT, line))]


def main(argv):
    files = argv[argv.index("--") + 1 :] if "--" in argv else tracked_python_files()
    banned, external_names = load_rules()
    errors = []
    for path in files:
        with open(os.path.join(ROOT, path), encoding="utf-8") as handle:
            errors.extend(check_source(path, handle.read(), banned, external_names))
    if errors:
        print("Python names use an abbreviation (AGENTS.md rule `names`). Spell the word out:", file=sys.stderr)
        print("\n".join(errors), file=sys.stderr)
        print(
            "Words are matched per snake_case or PascalCase part. Spell out the full word that fits the variable's "
            "actual meaning and type; do not respell the short form (`indx`). A name a third-party API forces on you "
            "(an override's name, a bpy property) keeps its spelling: add it to EXTERNAL_NAMES in "
            "cmake/CheckStyle.cmake.",
            file=sys.stderr,
        )
        return 1
    print(f"python names: {len(files)} files OK")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
