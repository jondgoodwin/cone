"""Tests for release.py's refusal of a conec that links the shared libLLVM.

    python tools/release/test_static.py
"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import release  # noqa: E402

STATIC = "\tlinux-vdso.so.1 (0x00007ffd)\n\tlibm.so.6 => /lib/x86_64-linux-gnu/libm.so.6 (0x00007f)\n\tlibc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x00007f)\n"
SHARED = STATIC + "\tlibLLVM.so.23.1 => /usr/lib/llvm-23/lib/libLLVM.so.23.1 (0x00007f)\n"


class StaticCheck(unittest.TestCase):
    def test_static_passes(self):
        self.assertEqual(release.llvm_linkage(STATIC), "static")

    def test_shared_is_refused_and_names_the_package(self):
        with self.assertRaises(release.ReleaseError) as caught:
            release.llvm_linkage(SHARED)
        self.assertIn("libpolly-23-dev", str(caught.exception))
        self.assertIn("libLLVM.so.23.1", str(caught.exception))


if __name__ == "__main__":
    unittest.main()
