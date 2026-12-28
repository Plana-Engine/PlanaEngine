#!/usr/bin/env python3
"""Opens every local-only scene (engine/content/local/scenes, which CI never sees) without a window, plays a few frames
and lists the ones that fail. Run it after pulling a change of the scene format.

    python scripts/dev/smoke_scenes.py
    python scripts/dev/smoke_scenes.py --all  # the committed scenes of the engine too

A local scene that fails because its format is old is migrated (scripts/content/migrate_scenes.py, with a backup) and
tried again. Local scenes that still fail are listed in scratch/logs/local_scenes_failed.txt, which the launcher menu
shows. A program older than its sources is refused: it cannot load scenes written for newer code.
"""

import argparse
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from built_program import REPO_ROOT, find_built_program  # noqa: E402

ROOT = Path(REPO_ROOT)
CONTENT = ROOT / "engine/content"
FAILED_LIST = ROOT / "scratch" / "logs" / "local_scenes_failed.txt"
MIGRATE = ROOT / "scripts" / "content" / "migrate_scenes.py"


def run(command):
    """(exit code, output lines), the log included."""
    done = subprocess.run(
        command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding="utf-8", errors="replace"
    )
    return done.returncode, done.stdout.splitlines()


def open_scene(program, scene, frames):
    logical = "engine://" + scene.relative_to(CONTENT).as_posix()
    return run([program, "--scene", logical, "--frames", str(frames)])


def migrate(scene):
    """Whether the file was of an old format."""
    _, lines = run([sys.executable, "-B", str(MIGRATE), str(scene)])
    return any(line.startswith("migrated ") for line in lines)


def problems(lines, levels):
    return list(dict.fromkeys(line for line in lines if line.startswith(tuple(f"[{level}]" for level in levels))))


def check(program, scene, frames):
    """Prints how one scene opens; returns why it failed, or None."""
    name = scene.relative_to(CONTENT).as_posix()
    is_local = name.startswith("local/")
    code, lines = open_scene(program, scene, frames)
    note = ""
    if code != 0 and is_local and migrate(scene):
        code, lines = open_scene(program, scene, frames)
        note = " (옛 형식을 자동 변환함, 원본: scratch/scene_backups)"
    told = problems(lines, ("ERROR", "WARN"))
    verdict = "FAIL" if code != 0 else "WARN" if told else "OK"
    print(f"  {verdict:<5} {name}{note}")
    for line in told:
        print(f"        {line}")
    if code == 0:
        return None
    return next(iter(problems(lines, ("ERROR",))), f"{name} (exit {code})")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--all", action="store_true", help="also open engine/content/scenes")
    parser.add_argument("--frames", type=int, default=5, help="frames to play in each scene (default 5)")
    args = parser.parse_args(argv)

    program, why_not = find_built_program()
    if program is None:
        print(f"smoke_scenes: {why_not}", file=sys.stderr)
        return 2
    FAILED_LIST.unlink(missing_ok=True)
    folders = [CONTENT / "local" / "scenes"] + ([CONTENT / "scenes"] if args.all else [])
    scenes = sorted(scene for folder in folders for scene in folder.rglob("*.scene.json"))
    failed = {scene: why for scene in scenes if (why := check(program, scene, args.frames))}
    failed_local = [why for scene, why in failed.items() if scene.is_relative_to(folders[0])]
    if failed_local:
        FAILED_LIST.parent.mkdir(parents=True, exist_ok=True)
        FAILED_LIST.write_text("\n".join(failed_local) + "\n", encoding="utf-8")
    print(f"{len(scenes) - len(failed)}/{len(scenes)}개 씬 로드 성공")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
