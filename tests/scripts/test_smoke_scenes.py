#!/usr/bin/env python3
"""Test for scripts/dev/smoke_scenes.py: what it tells of scenes that open, warn, fail and are of an old format."""

import contextlib
import io
import sys
import tempfile
import unittest
import unittest.mock
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts" / "dev"))
import smoke_scenes  # noqa: E402

ENDS = {
    "engine://local/scenes/fine.scene.json": (0, ["[INFO][Runtime] started"]),
    "engine://local/scenes/warns.scene.json": (0, ["[WARN][Render] no texture", "[WARN][Render] no texture"]),
    "engine://local/scenes/broken.scene.json": (1, ["[ERROR][Runtime] unknown component 'Dor'"]),
    "engine://local/scenes/crashes.scene.json": (-11, []),
    "engine://scenes/committed.scene.json": (1, ["[ERROR][Runtime] not listed"]),
}


class SmokeScenesTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        for logical in ENDS:
            path = self.root / "engine/content" / logical.removeprefix("engine://")
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("{}", encoding="utf-8")
        self.old = set()

    def run_program(self, command):
        if "--scene" not in command:
            migrated = Path(command[-1]).name in self.old
            self.old.discard(Path(command[-1]).name)
            return 0, [f"migrated {command[-1]}"] if migrated else []
        logical = command[command.index("--scene") + 1]
        return (1, ["[ERROR][Runtime] old format"]) if Path(logical).name in self.old else ENDS[logical]

    def main(self, *arguments):
        printed = io.StringIO()
        with (
            unittest.mock.patch.multiple(
                smoke_scenes,
                CONTENT=self.root / "engine/content",
                FAILED_LIST=self.root / "failed.txt",
                find_built_program=lambda: ("plana", None),
                run=self.run_program,
            ),
            contextlib.redirect_stdout(printed),
        ):
            return smoke_scenes.main(list(arguments)), printed.getvalue()

    def test_local_scenes_that_fail_are_listed(self):
        self.old = {"fine.scene.json"}
        code, printed = self.main("--all")
        self.assertEqual(code, 1)
        self.assertIn("OK    local/scenes/fine.scene.json (", printed)
        self.assertEqual(printed.count("no texture"), 1)
        self.assertIn("FAIL  scenes/committed.scene.json", printed)
        listed = (self.root / "failed.txt").read_text(encoding="utf-8").splitlines()
        self.assertEqual(
            listed, ["[ERROR][Runtime] unknown component 'Dor'", "local/scenes/crashes.scene.json (exit -11)"]
        )

    def test_without_failures_no_list_is_left(self):
        (self.root / "failed.txt").write_text("old", encoding="utf-8")
        for name in ("broken", "crashes"):
            (self.root / "engine/content" / "local" / "scenes" / f"{name}.scene.json").unlink()
        self.assertEqual(self.main()[0], 0)
        self.assertFalse((self.root / "failed.txt").exists())


if __name__ == "__main__":
    unittest.main()
