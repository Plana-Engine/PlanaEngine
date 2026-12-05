#!/usr/bin/env python3
"""Test for scripts/migrate_scenes.py (CTest `plana_migrate_scenes_test`): old keys are renamed or removed once, with a
backup, and current scenes stay untouched."""

import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts"))
import migrate_scenes  # noqa: E402


class MigrateScenesTest(unittest.TestCase):
    def test_renames_old_keys_once_and_keeps_a_backup(self):
        old = {"entities": [{"components": {"Animator": {"anim_graph_profile": "x", "gone": 1, "looping": True}}}]}
        renames = {"Animator": {"anim_graph_profile": "animation_graph_profile", "gone": None}}
        with tempfile.TemporaryDirectory() as directory:
            scene = Path(directory) / "old.scene.json"
            scene.write_text(json.dumps(old), encoding="utf-8")
            backups = Path(directory) / "backups"
            with mock.patch.object(migrate_scenes, "RENAMED_FIELDS", renames):
                self.assertTrue(migrate_scenes.migrate(scene, backups))
                self.assertFalse(migrate_scenes.migrate(scene, backups))
            animator = json.loads(scene.read_text(encoding="utf-8"))["entities"][0]["components"]["Animator"]
            self.assertEqual(animator, {"animation_graph_profile": "x", "looping": True})
            saved = list(backups.rglob("old.scene.json"))
            self.assertEqual([json.loads(path.read_text(encoding="utf-8")) for path in saved], [old])

    def test_converts_the_removed_locomotion_blend_mode(self):
        scene = {"entities": [{"components": {"Animator": {"mode": "LocomotionBlend", "idle_clip_path": "x"}}}]}
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual(scene["entities"][0]["components"]["Animator"], {"mode": "AnimationGraph"})


if __name__ == "__main__":
    unittest.main()
