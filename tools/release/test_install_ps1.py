"""Tests for install.ps1.in's PATH step and Build Tools text. They run the two
functions on their own, given strings: nothing reads or writes this machine's
PATH, and nothing is installed.

    python tools/release/test_install_ps1.py
"""
import re
import shutil
import subprocess
import unittest
from pathlib import Path

SOURCE = Path(__file__).resolve().parent / "install.ps1.in"
POWERSHELL = shutil.which("powershell") or shutil.which("pwsh")


def function(name: str) -> str:
    text = SOURCE.read_text(encoding="utf-8")
    found = re.search(rf"^function {name}\b.*?^}}", text, re.M | re.S)
    assert found, name
    return found.group(0)


def run(script: str) -> str:
    done = subprocess.run([POWERSHELL, "-NoProfile", "-Command", script],
                          capture_output=True, text=True, timeout=120)
    assert done.returncode == 0, done.stderr
    return done.stdout.replace("\r\n", "\n").rstrip("\n")


@unittest.skipIf(POWERSHELL is None, "no PowerShell")
class InstallScript(unittest.TestCase):
    BIN = r"C:\Users\me\AppData\Local\Cone\bin"

    def path_with_bin(self, user_path: str | None) -> str:
        arg = "$null" if user_path is None else f"'{user_path}'"
        return run(function("Get-PathWithBin") + f"\nGet-PathWithBin {arg} '{self.BIN}'")

    def test_no_path(self):
        self.assertEqual(self.path_with_bin(None), self.BIN)

    def test_one_entry_is_not_glued(self):
        self.assertEqual(self.path_with_bin(r"C:\Windows"), rf"C:\Windows;{self.BIN}")

    def test_several_entries(self):
        self.assertEqual(self.path_with_bin(r"C:\a;C:\b"), rf"C:\a;C:\b;{self.BIN}")

    def test_bin_already_there_is_left_alone(self):
        both = rf"C:\a;{self.BIN}"
        self.assertEqual(self.path_with_bin(both), both)

    def test_glued_entry_becomes_two(self):
        self.assertEqual(self.path_with_bin(r"C:\WindowsApps" + self.BIN),
                         rf"C:\WindowsApps;{self.BIN}")

    def test_build_tools_text_with_and_without_winget(self):
        advice = function("Get-BuildToolsAdvice")
        without = run(advice + "\nGet-BuildToolsAdvice $false")
        with_winget = run(advice + "\nGet-BuildToolsAdvice $true")
        print("\n-- winget absent --\n" + without + "\n-- winget present --\n" + with_winget)
        self.assertIn("https://aka.ms/vs/17/release/vs_BuildTools.exe", without)
        self.assertNotIn("winget", without)
        self.assertIn("https://aka.ms/vs/17/release/vs_BuildTools.exe", with_winget)
        self.assertIn("winget install Microsoft.VisualStudio.2022.BuildTools", with_winget)

    def test_unpack_prefers_tar_and_falls_back_to_expand_archive(self):
        text = SOURCE.read_text(encoding="utf-8")
        tar = text.index("& $tar.Source -xf $zip")
        expand = text.index("Expand-Archive -LiteralPath $zip")
        self.assertLess(tar, expand)
        self.assertIn("if (-not $unpackedWith)", text)


if __name__ == "__main__":
    unittest.main()
