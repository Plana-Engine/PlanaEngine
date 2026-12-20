#!/usr/bin/env python3
"""Test for scripts/check/check_python_names.py (CTest `plana_check_python_names_test`): Python names follow the banned
abbreviation list of scripts/check/check_style.py, and the repository's own scripts pass. Standard library only."""

import os
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts", "check"))
import check_python_names  # noqa: E402

BANNED, EXTERNAL_NAMES = check_python_names.load_rules()


def errors_for(source, path="sample.py"):
    return check_python_names.check_source(path, source, BANNED, EXTERNAL_NAMES)


class CheckPythonNamesTest(unittest.TestCase):
    def test_reads_the_style_rules(self):
        self.assertEqual(BANNED["idx"], ("Idx", None))
        self.assertEqual(BANNED["dt"], ("Dt", "DeltaSec"))
        self.assertIn("pos", BANNED)
        self.assertNotIn("min", BANNED)
        self.assertIn("RelWithDebInfo", EXTERNAL_NAMES)

    def test_word_parts_of_every_case_style(self):
        for name in ("idx", "foo_idx", "idx0", "FOO_IDX", "FooIdx", "_idx"):
            with self.subTest(name=name):
                self.assertEqual(len(errors_for(f"{name} = 1\n")), 1)
        for name in ("index", "width", "vec3_scale", "mat4_identity", "rec709", "min_value", "user_id", "__init__"):
            with self.subTest(name=name):
                self.assertEqual(errors_for(f"{name} = 1\n"), [])

    def test_checks_names_the_file_creates(self):
        source = (
            "import numpy as np_mat\n"
            "class PosCache:\n"
            "    def __init__(self, tmp):\n"
            "        self.prev = tmp\n"
            "def load(path, *, out_dir=None, **opts):\n"
            "    for idx, val in enumerate(path):\n"
            "        pass\n"
            "    with open(path) as fh_obj:\n"
            "        pass\n"
            "    try:\n"
            "        pass\n"
            "    except OSError as err:\n"
            "        pass\n"
            "    return [vec for vec in path]\n"
        )
        hits = {line.split(": ")[1].split(" ")[0] for line in errors_for(source)}
        expected = {"np_mat", "PosCache", "tmp", "prev", "out_dir", "opts", "idx", "val", "fh_obj", "err", "vec"}
        self.assertEqual(hits, expected)

    def test_ignores_names_it_only_reads_strings_and_comments(self):
        source = (
            "import os\n"
            "stem, extension = os.path.splitext('a.txt')  # ext\n"
            "data = {'pos': 1, 'out_dir': args.out_dir}\n"
            "print(sep='-', end='')\n"
        )
        self.assertEqual(errors_for(source), [])

    def test_module_file_name_is_checked(self):
        self.assertEqual(len(errors_for("x = 1\n", path="scripts/downloads_dir.py")), 1)

    def test_error_reports_convention_hint_or_banned_word(self):
        (convention_error,) = errors_for("dt = 1\n")
        self.assertIn("write DeltaSec instead of Dt", convention_error)
        (plain_error,) = errors_for("prev = 1\n")
        self.assertIn("banned abbreviation Prev", plain_error)

    def test_repository_scripts_pass(self):
        self.assertEqual(check_python_names.main([]), 0)


if __name__ == "__main__":
    unittest.main()
