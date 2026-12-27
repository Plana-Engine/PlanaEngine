"""Finds the engine's programs that cargo built in this checkout, for the scripts that run them."""

import glob
import os
import re

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))


def find_built_program(name="plana", profile="", repo_root=REPO_ROOT):
    """The program of this cargo profile, else the newest one: (path, None) or (None, why there is none to run)."""
    file_name = name + (".exe" if os.name == "nt" else "")
    target = os.path.join(repo_root, "target")
    found = glob.glob(os.path.join(target, "*", file_name))
    if not found:
        return None, f"no {file_name} in {target}; build it first (cargo build)"
    program = max([path for path in found if profile_of(path) == profile] or found, key=modified_sec)
    source = newer_source(program)
    if source:
        option = "" if profile_of(program) == "debug" else f" --profile {profile_of(program)}"
        return None, f"{program} is older than {source}; build it first (cargo build{option})"
    return program, None


def profile_of(program):
    return os.path.basename(os.path.dirname(program))


def newer_source(program):
    """What changed after cargo built the program: a source of those that it wrote down, or the engine's shared library,
    which `cargo test` builds without the programs, so that they do not start; "" when nothing did."""
    built_sec = modified_sec(program)
    try:
        with open(os.path.splitext(program)[0] + ".d", encoding="utf-8") as handle:
            listed = handle.read().partition(": ")[2]
    except OSError:
        return ""
    libraries = glob.glob(os.path.join(os.path.dirname(program), "*plana_engine_library.*"))
    libraries = [path for path in libraries if path.endswith((".so", ".dll"))]
    sources = libraries + [path.replace("\\ ", " ") for path in re.split(r"(?<!\\)\s+", listed) if path]
    return next((path for path in sources if modified_sec(path) > built_sec), "")


def modified_sec(path):
    try:
        return os.path.getmtime(path)
    except OSError:
        return 0.0
