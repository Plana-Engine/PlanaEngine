"""Runs the two programs."""

import glob
import json
import os
import re
import shutil
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

GAMES = ["showcase", "first_person_sample", "horror_sample", "third_person_sample"]
ROOT = Path(__file__).resolve().parents[2]
RUST = ROOT / "target/release/plana_compare"

Case = list[dict]
Lines = dict[int, list[str]]


class Engines:
    def __init__(self, cpp: Path, out: Path):
        self.cpp = cpp.resolve()
        self.out = out.resolve()
        self.oracle = self.out / "oracle"
        # More files for the game's content, by their path in it.
        self.extra: list[tuple[str, bytes]] = []

    def types(self, module: str) -> dict:
        """What the C++ program says of the types that `module` registers."""
        return self._types(self.oracle, module, "cpp")

    def rust_types(self, module: str) -> dict:
        return self._types(RUST, module, "rust")

    def _types(self, program: Path, module: str, name: str) -> dict:
        file = self.out / f"types_{module}_{name}.json"
        if name == "rust" or not file.exists() or file.stat().st_mtime < program.stat().st_mtime:
            subprocess.run([program, "types", module, file], check=True, capture_output=True)
        return json.loads(file.read_text())

    def content_files(self, game: str, ending: str) -> dict[str, Path]:
        """By content path, the engine's and the game's files."""
        files = {}
        for scheme, folder in (("game://", self.cpp / "games" / game / "content"), ("engine://", self.cpp / "content")):
            for file in sorted(glob.glob(f"{folder}/**/*{ending}", recursive=True)):
                if "/shaders/" not in file:
                    files[scheme + os.path.relpath(file, folder)] = Path(file)
        return files

    def run(self, cases: list[Case], game: str, name: str) -> tuple[Lines, Lines]:
        """Gives for every case the lines of the C++ program and those of the Rust one."""
        workers = max(1, (os.cpu_count() or 2) // 2)
        size = max(1, -(-len(cases) // workers))
        folder = self.out / "work" / f"{name}_{game}"
        cpp: Lines = {}
        rust: Lines = {}
        with ThreadPoolExecutor(2 * workers) as pool:
            running = [
                (first, lines, pool.submit(self._run_some, program, game, cases[first : first + size], where))
                for first in range(0, len(cases), size)
                for program, lines, where in (
                    (self.oracle, cpp, folder / f"cpp{first}"),
                    (RUST, rust, folder / f"rust{first}"),
                )
            ]
            for first, lines, result in running:
                lines.update({first + case: found for case, found in result.result().items()})
        return cpp, rust

    def run_cpp(self, cases: list[Case], game: str, name: str) -> Lines:
        return self._run_some(self.oracle, game, cases, self.out / "work" / f"{name}_{game}_first")

    def _run_some(self, program: Path, game: str, cases: list[Case], where: Path) -> Lines:
        shutil.rmtree(where, ignore_errors=True)
        for path, file in self.content_files(game, ".json").items():
            copy = where / path.replace("://", "/")
            copy.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(file, copy)
        (where / "game").mkdir(parents=True, exist_ok=True)
        for path, content in self.extra:
            copy = where / "game" / path
            copy.parent.mkdir(parents=True, exist_ok=True)
            copy.write_bytes(content)

        found: Lines = {}
        start = 0
        while start < len(cases):
            operations, out = where / "operations", where / "out"
            operations.write_text("".join(json.dumps(case) + "\n" for case in cases[start:]))
            result = subprocess.run(
                [program, "run", game, where / "game", operations, out, where / "engine"],
                cwd=where,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.PIPE,
                timeout=900,
            )
            last = 0
            for line in out.read_text(errors="surrogateescape").split("\n"):
                if parts := re.match(r"(\d+) \d+ (.*)$", line, re.S):
                    last = int(parts[1])
                    found.setdefault(start + last, []).append(parts[2])
            if result.returncode == 0:
                break
            # The program died in the middle of a line. Go on with the next case.
            lines = found.setdefault(start + last, [])
            if lines and not lines[-1]:
                lines.pop()
            lines.append(f"CRASH {result.returncode} {result.stderr.decode(errors='replace').strip()[-200:]}")
            start += last + 1
        return found


def with_rust_libraries(profile: str) -> dict[str, str]:
    """The environment in which an example that uses the runtime finds the engine library and `std`."""
    std = subprocess.run(["rustc", "--print", "target-libdir"], cwd=ROOT, capture_output=True, text=True, check=True)
    name = "PATH" if os.name == "nt" else "LD_LIBRARY_PATH"
    folders = [str(ROOT / "target" / profile), std.stdout.strip(), os.environ.get(name, "")]
    return os.environ | {name: os.pathsep.join(filter(None, folders))}
