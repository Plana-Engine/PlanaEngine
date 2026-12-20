#!/usr/bin/env python3
"""Test for scripts/check/clang_tidy_cache.py (CTest `plana_clang_tidy_cache_test`): two copies of one source tree (git
worktrees) share cache entries even though every path in their commands differs; an edited header is a miss in the
other copy too; replayed output names the copy that replays it; entries unused for 30 days are pruned. Fake
clang-tidy and compiler scripts stand in for the real tools. Standard library only."""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))

FAKE_TIDY = """
import os, sys
with open(os.environ["FAKE_TIDY_RUNS"], "a") as runs:
    runs.write("run\\n")
print("checked " + sys.argv[-1])
"""

# GCC-style driver: `-M -MF <file>` writes the make rule naming the source and the header next to it.
FAKE_COMPILER = """
import os, sys
args = sys.argv[1:]
source = [arg for arg in args if arg.endswith(".cpp")][0]
header = os.path.join(os.path.dirname(source), "a.h")
with open(args[args.index("-MF") + 1], "w") as rule:
    rule.write("a.o: " + source + " " + header + "\\n")
"""


class ClangTidyCacheTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.mkdtemp(prefix="plana_clang_tidy_cache_")
        self.cache = os.path.join(self.temporary, "cache")
        self.runs = os.path.join(self.temporary, "runs.txt")
        self.trees = [self.make_tree("tree_a"), self.make_tree("tree_b")]

    def tearDown(self):
        shutil.rmtree(self.temporary, ignore_errors=True)

    def make_tree(self, name):
        tree = os.path.join(self.temporary, name)
        os.makedirs(os.path.join(tree, "scripts", "check"))
        os.makedirs(os.path.join(tree, "src"))
        shutil.copy(
            os.path.join(ROOT, "scripts", "check", "clang_tidy_cache.py"), os.path.join(tree, "scripts", "check")
        )
        for file_name, text in (("fake_tidy.py", FAKE_TIDY), ("fake_compiler.py", FAKE_COMPILER)):
            with open(os.path.join(tree, "scripts", "check", file_name), "w", encoding="utf-8") as file:
                file.write(text)
        self.write(tree, "src/a.h", "int A();\n")
        self.write(tree, "src/a.cpp", '#include "a.h"\n')
        return tree

    @staticmethod
    def write(tree, relative, text):
        with open(os.path.join(tree, relative), "w", encoding="utf-8") as file:
            file.write(text)

    def run_cached(self, tree):
        source = os.path.join(tree, "src", "a.cpp")
        command = [
            sys.executable,
            "-B",
            os.path.join(tree, "scripts", "check", "clang_tidy_cache.py"),
            "--cache-dir=" + self.cache,
        ]
        command += [sys.executable, os.path.join(tree, "scripts", "check", "fake_tidy.py"), source, "--"]
        command += [
            sys.executable,
            os.path.join(tree, "scripts", "check", "fake_compiler.py"),
            "-I" + tree,
            "-c",
            source,
        ]
        environment = dict(os.environ, FAKE_TIDY_RUNS=self.runs)
        result = subprocess.run(command, capture_output=True, text=True, env=environment, check=True)
        return result.stdout.strip()

    def tidy_runs(self):
        if not os.path.exists(self.runs):
            return 0
        with open(self.runs, encoding="utf-8") as file:
            return len(file.readlines())

    def test_other_tree_hits_and_replays_its_own_paths(self):
        tree_a, tree_b = self.trees
        self.assertEqual(self.run_cached(tree_a), "checked " + os.path.join(tree_a, "src", "a.cpp"))
        self.assertEqual(self.tidy_runs(), 1)

        self.assertEqual(self.run_cached(tree_b), "checked " + os.path.join(tree_b, "src", "a.cpp"))
        self.assertEqual(self.tidy_runs(), 1, "the second tree must reuse the first tree's result")

        entries = [
            os.path.join(folder, name)
            for folder, _, names in os.walk(self.cache)
            for name in names
            if name.endswith(".json")
        ]
        self.assertEqual(len(entries), 1)
        with open(entries[0], encoding="utf-8") as file:
            stored = file.read()
        self.assertNotIn(os.path.basename(tree_a), stored, "stored entries must not name the tree that wrote them")
        self.assertTrue(all("<plana-source-root>" in path for path in json.loads(stored)["dependencies"]))

    def test_edited_header_misses_in_other_tree(self):
        tree_a, tree_b = self.trees
        self.run_cached(tree_a)
        self.write(tree_b, "src/a.h", "int A();\nint B();\n")
        self.run_cached(tree_b)
        self.assertEqual(self.tidy_runs(), 2)

    def test_store_prunes_entries_unused_for_30_days(self):
        tree_a, tree_b = self.trees
        self.run_cached(tree_a)
        old = os.path.join(self.cache, "00", "old.json")
        os.makedirs(os.path.dirname(old))
        with open(old, "w", encoding="utf-8") as file:
            file.write("{}")
        long_ago = time.time() - 31 * 24 * 60 * 60
        os.utime(old, (long_ago, long_ago))
        os.remove(os.path.join(self.cache, ".last-prune"))
        self.write(tree_b, "src/a.h", "int B();\n")
        self.run_cached(tree_b)
        self.assertFalse(os.path.exists(old))
        self.assertTrue(os.path.exists(os.path.join(self.cache, ".last-prune")))


if __name__ == "__main__":
    unittest.main()
