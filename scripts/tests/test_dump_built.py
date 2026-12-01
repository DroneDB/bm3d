#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A file the command line writes now, for a model far from zero, read by scripts/dump.py as a
program: the origin is in its metadata, the content hash it prints is the one of the file, and it
is the same file for one thread and for several. The tests are skipped when the program is not built
(BM3D_EXE, or build/bm3d).

  python3 -m unittest discover -s scripts/tests
"""
import json
import math
import os
import re
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
DUMP = os.path.join(os.path.dirname(HERE), "dump.py")
EXE = os.environ.get("BM3D_EXE") or os.path.join(ROOT, "build", "bm3d")

FIRST_X, FIRST_Y = 1200133.06, 8179735.03


def write_far_grid(folder, cells=40):
    lines = []
    for i in range(cells + 1):
        for j in range(cells + 1):
            lines.append("v %.3f %.3f %.4f" % (FIRST_X + i * 0.5, FIRST_Y + j * 0.5, 20 + 3 * math.sin(i / 7) * math.cos(j / 5)))
    ident = lambda i, j: i * (cells + 1) + j + 1
    for i in range(cells):
        for j in range(cells):
            a, b, c, d = ident(i, j), ident(i + 1, j), ident(i + 1, j + 1), ident(i, j + 1)
            lines.append("f %d %d %d" % (a, b, c))
            lines.append("f %d %d %d" % (a, c, d))
    path = os.path.join(folder, "far.obj")
    with open(path, "w") as handle:
        handle.write("\n".join(lines) + "\n")
    return path


@unittest.skipUnless(os.path.isfile(EXE) and os.access(EXE, os.X_OK), "bm3d is not built")
class BuiltFileTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory()
        cls.model = write_far_grid(cls.folder.name)
        cls.files = {}
        for threads in (1, 4):
            out = os.path.join(cls.folder.name, "far-%d.bm3d" % threads)
            done = subprocess.run([EXE, "--threads", str(threads), cls.model, out], capture_output=True, text=True)
            assert done.returncode == 0, done.stderr
            cls.files[threads] = out

    @classmethod
    def tearDownClass(cls):
        cls.folder.cleanup()

    def dump(self, *arguments, path=None):
        return subprocess.run([sys.executable, "-I", DUMP, *arguments, path or self.files[1]], capture_output=True, text=True)

    def test_the_metadata_says_where_the_origin_is_and_the_bounds_are_in_input_units(self):
        done = self.dump("--metadata")
        self.assertEqual(done.returncode, 0, done.stderr)
        metadata = json.loads(done.stdout[done.stdout.index("\n{") + 1:])
        self.assertEqual(metadata["bm3dOrigin"], [1200133, 8179735, 0])
        low, high = metadata["source"]["bounds"]["min"], metadata["source"]["bounds"]["max"]
        self.assertAlmostEqual(low[0], FIRST_X, places=3)
        self.assertAlmostEqual(low[1], FIRST_Y, places=3)
        self.assertAlmostEqual(high[0], FIRST_X + 20, delta=0.001)

    def test_the_hash_it_prints_is_the_same_on_one_thread_and_on_four(self):
        hashes = []
        for threads in (1, 4):
            done = self.dump("--hash", path=self.files[threads])
            self.assertEqual(done.returncode, 0, done.stderr)
            self.assertRegex(done.stdout.strip(), r"^[0-9a-f]{64}$")
            hashes.append(done.stdout.strip())
        self.assertEqual(hashes[0], hashes[1])

    def test_the_summary_and_the_node_listing_say_the_checks_of_the_file_hold(self):
        for arguments in ((), ("--nodes",)):
            done = self.dump(*arguments)
            self.assertEqual(done.returncode, 0, done.stderr)
            self.assertIn("every corto stream agrees with the index", done.stdout)
            self.assertIsNone(re.search(r"\b(error|bad|invalid)\b", done.stderr, re.I), done.stderr)


if __name__ == "__main__":
    unittest.main()
