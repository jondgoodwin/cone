#!/usr/bin/env python3
"""Tests of build_site.py and of conec --docs, in scratch folders only.

    python tools/library/test_build_site.py [--conec <conec>] [--old-conec <conec of master>]

  determinism    two builds of the same repository are identical, file for file
  failure        a package whose conec --docs fails gets its page from --previous, else a GitHub link,
                 is named in <out>.result.json, and the run still exits 0
  imports        a package with a file named like its import (src/core.cone beside `import core`):
                 this branch's conec gives the JSON; --old-conec (if given) fails on it
"""
import filecmp
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BUILD = os.path.join(HERE, "build_site.py")
ARGS = {"conec": None, "old": None}
VICTIM = "fs"


def conec_path():
    for c in (ARGS["conec"], os.environ.get("CONEC"),
              os.path.join(ROOT, "build", "x64-release", "conec.exe"), os.path.join(ROOT, "build", "x64-release", "conec")):
        if c and os.path.isfile(c):
            return os.path.abspath(c)
    raise unittest.SkipTest("no conec")


def build(out, conec, previous=None):
    cmd = [sys.executable, BUILD, "--out", out, "--conec", conec]
    if previous:
        cmd += ["--previous", previous]
    return subprocess.run(cmd, capture_output=True, text=True)


def same_tree(a, b):
    """The differences between two folders: names only in one, and files whose bytes differ."""
    diffs = []

    def walk(cmp, prefix):
        diffs.extend(prefix + n for n in cmp.left_only + cmp.right_only)
        for n in cmp.common_files:
            with open(os.path.join(cmp.left, n), "rb") as x, open(os.path.join(cmp.right, n), "rb") as y:
                if x.read() != y.read():
                    diffs.append(prefix + n)
        for n, sub in cmp.subdirs.items():
            walk(sub, prefix + n + "/")
    walk(filecmp.dircmp(a, b), "")
    return diffs


def failing_conec(scratch, victim):
    """A conec that does what the real one does, except that for the victim's package it prints no JSON."""
    real = conec_path()
    key = "packages/%s/" % victim if victim else ""       # no victim: every package fails
    script = os.path.join(scratch, "conec_fail.py")
    with open(script, "w", newline="\n") as f:
        f.write("import subprocess, sys\n"
                "if %r in ' '.join(a.replace(chr(92), '/') for a in sys.argv[1:]):\n"
                "    print('Error 9999: broken on purpose')\n"
                "    sys.exit(1)\n"
                "sys.exit(subprocess.run([%r] + sys.argv[1:]).returncode)\n" % (key, real))
    if os.name == "nt":
        path = os.path.join(scratch, "conec-fail.bat")
        text = '@echo off\r\n"%s" "%s" %%*\r\n' % (sys.executable, script)
    else:
        path = os.path.join(scratch, "conec-fail.sh")
        text = '#!/bin/sh\nexec "%s" "%s" "$@"\n' % (sys.executable, script)
    with open(path, "w", newline="") as f:
        f.write(text)
    os.chmod(path, 0o755)
    return path


class SiteTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="zz-site-test-")
        cls.conec = conec_path()
        cls.a = os.path.join(cls.tmp, "a")
        cls.b = os.path.join(cls.tmp, "b")
        cls.run_a = build(cls.a, cls.conec)
        cls.run_b = build(cls.b, cls.conec)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def test_builds_work(self):
        self.assertEqual(self.run_a.returncode, 0, self.run_a.stderr)
        self.assertEqual(self.run_b.returncode, 0, self.run_b.stderr)
        with open(self.a + ".result.json", encoding="utf-8") as f:
            result = json.load(f)
        self.assertEqual(result["failed"], [])
        self.assertIn("packages/%s.html" % VICTIM, result["pages"])

    def test_determinism(self):
        diffs = same_tree(self.a, self.b)
        count = sum(len(files) for _, _, files in os.walk(self.a))
        print("determinism: %d files compared, %d differ" % (count, len(diffs)))
        self.assertEqual(diffs, [])
        with open(self.a + ".result.json", "rb") as x, open(self.b + ".result.json", "rb") as y:
            self.assertEqual(x.read(), y.read())

    def test_failure_uses_previous(self):
        bad = failing_conec(self.tmp, VICTIM)
        out = os.path.join(self.tmp, "with-prev")
        run = build(out, bad, previous=self.a)
        self.assertEqual(run.returncode, 0, run.stderr)
        with open(out + ".result.json", encoding="utf-8") as f:
            result = json.load(f)
        self.assertEqual([f["package"] for f in result["failed"]], [VICTIM])
        self.assertEqual(result["failed"][0]["page"], "from --previous")
        self.assertIn("Error 9999", result["failed"][0]["why"])
        with open(os.path.join(out, "packages", VICTIM + ".html"), "rb") as x, \
                open(os.path.join(self.a, "packages", VICTIM + ".html"), "rb") as y:
            self.assertEqual(x.read(), y.read())
        print("failure with --previous: page copied from --previous; named in result.json:", result["failed"][0])
        # the one failing package is the only difference from the good site
        self.assertEqual(same_tree(self.a, out), [])

    def test_failure_without_previous_links_github(self):
        bad = failing_conec(self.tmp, VICTIM)
        out = os.path.join(self.tmp, "no-prev")
        run = build(out, bad)
        self.assertEqual(run.returncode, 0, run.stderr)
        with open(out + ".result.json", encoding="utf-8") as f:
            result = json.load(f)
        self.assertEqual([f["package"] for f in result["failed"]], [VICTIM])
        self.assertEqual(result["failed"][0]["page"], "GitHub link")
        self.assertFalse(os.path.exists(os.path.join(out, "packages", VICTIM + ".html")))
        for name in ("a-to-z.html", "search-index.js"):
            with open(os.path.join(out, name), encoding="utf-8") as f:
                text = f.read()
            self.assertNotIn("packages/%s.html" % VICTIM, text, name)
            self.assertIn("github.com/jondgoodwin/cone/", text, name)
        print("failure without --previous: no page; A to Z and the index link to GitHub; named in result.json:", result["failed"][0])

    def test_all_fail_is_an_error(self):
        out = os.path.join(self.tmp, "none")
        run = build(out, failing_conec(self.tmp, None))
        self.assertNotEqual(run.returncode, 0)
        self.assertFalse(os.path.exists(out))


class ImportsTests(unittest.TestCase):
    """conec --docs does not load imports, so a file named like an import is not mistaken for it."""

    def scratch_package(self, tmp):
        dst = os.path.join(tmp, "llvmc")
        shutil.copytree(os.path.join(ROOT, "packages", "llvmc"), dst)
        return os.path.join(dst, "src", "llvmc.cone")

    def docs(self, conec, src, tmp):
        out = os.path.join(tmp, "o")
        os.makedirs(out, exist_ok=True)
        return subprocess.run([conec, "--docs", "-o", out, src], capture_output=True)

    def test_llvmc_copy(self):
        with tempfile.TemporaryDirectory(prefix="zz-imports-test-") as tmp:
            src = self.scratch_package(tmp)
            self.assertTrue(os.path.isfile(os.path.join(os.path.dirname(src), "core.cone")),
                            "packages/llvmc/src/core.cone is the file that has the import's name")
            run = self.docs(conec_path(), src, tmp)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("items", json.loads(run.stdout.decode("utf-8")))
            print("imports: this branch's conec gives JSON for a copy of llvmc (src/core.cone beside `import core`)")
            if ARGS["old"]:
                old = self.docs(ARGS["old"], src, tmp)
                print("imports: master's conec on the same copy: exit %d, %s" % (old.returncode, (old.stdout + old.stderr).decode("utf-8", "replace").strip()[:120]))
                self.assertNotEqual(old.returncode, 0)


if __name__ == "__main__":
    argv = [sys.argv[0]]
    rest = sys.argv[1:]
    while rest:
        if rest[0] == "--conec":
            ARGS["conec"] = rest[1]
            rest = rest[2:]
        elif rest[0] == "--old-conec":
            ARGS["old"] = rest[1]
            rest = rest[2:]
        else:
            argv.append(rest[0])
            rest = rest[1:]
    unittest.main(argv=argv, verbosity=2)
