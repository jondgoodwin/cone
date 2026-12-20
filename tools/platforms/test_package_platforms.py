"""Tests of package_platforms.py: python tools/platforms/test_package_platforms.py"""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from _run import LONG, run as run_limited  # noqa: E402

TOOL = Path(__file__).resolve().parent / "package_platforms.py"


def make(root: Path, name: str, os_line: str = "", link: str = "", src: str = "", imports=()):
    folder = root / name
    (folder / "src").mkdir(parents=True)
    (folder / "congo.toml").write_text(
        f'[package]\nname = "{name}"\nversion = "0.1.0"\noutput = "library"\n{os_line}\n{link}',
        encoding="utf-8")
    body = "".join(f"import {i} use *;\n" for i in imports) + src
    (folder / "src" / f"{name}.cone").write_text(f"mod {name};\n{body}", encoding="utf-8")


def run(root: Path, *args):
    return run_limited([sys.executable, "-I", str(TOOL), *args, "--packages", str(root)], LONG,
                       capture_output=True, text=True)


class Platforms(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_list_run_skipped_and_unverifiable(self):
        make(self.root, "plain")
        make(self.root, "winonly", '# kernel32 calls\nos = ["windows"]')
        make(self.root, "sdlish", link='[link]\nlibraries = ["SDL3"]\n')
        make(self.root, "usessdl", imports=["sdlish"])
        lacks = self.root / "lacks.txt"
        lacks.write_text("# the box\nSDL3\n", encoding="utf-8")
        out = run(self.root, "list", "--lacks", str(lacks)).stdout.splitlines()
        self.assertIn("plain run", out)
        self.assertIn("winonly skipped kernel32 calls", out)
        self.assertIn("sdlish unverifiable needs SDL3, which the box lacks", out)
        self.assertIn("usessdl unverifiable needs SDL3, which the box lacks", out)
        self.assertEqual(run(self.root, "run", "--lacks", str(lacks)).stdout.split(), ["plain"])
        # no lacks file: nothing is unverifiable
        self.assertEqual(sorted(run(self.root, "run").stdout.split()), ["plain", "sdlish", "usessdl"])
        # a skipped package without a comment gives its declaration as the reason
        make(self.root, "bare", 'os = ["windows"]')
        self.assertIn("bare skipped declared windows only", run(self.root, "list").stdout)

    def test_static_check_flags_unguarded_system_externs_and_windows_imports(self):
        extern = "extern { fn @c(system) Sleep(ms: u32); }\n"
        make(self.root, "bad", src=extern)
        make(self.root, "guarded", src="#if #os == .windows { " + extern + "}\n")
        make(self.root, "declared", 'os = ["windows"]', src=extern)
        make(self.root, "importer", imports=["declared"])
        run1 = run(self.root, "static")
        self.assertEqual(run1.returncode, 1)
        lines = run1.stdout.splitlines()
        self.assertEqual(len(lines), 2, lines)
        self.assertTrue(lines[0].startswith("bad: claims linux, but src/bad.cone has @c(system)"))
        self.assertEqual(lines[1], "importer: claims linux, but imports declared, which does not")

    def sdl(self):
        make(self.root, "sdl", link='[link]\nlibraries = ["SDL3"]\n')

    def program(self, name: str, folder: str, file: str, *imports):
        (self.root / name / folder).mkdir(exist_ok=True)
        body = "".join(f"import {i};\n" for i in imports)
        (self.root / name / folder / f"{file}.cone").write_text(body, encoding="utf-8")

    def static(self, *args):
        done = run(self.root, "static", *args)
        return done.returncode, done.stdout.splitlines()

    def test_an_undeclared_heavy_package_fails_with_the_chain(self):
        self.sdl()
        make(self.root, "mesher", 'reaches = ["sdl"]', imports=["sdl"])
        make(self.root, "sculpt", imports=["mesher"])
        self.assertEqual(self.static(), (1, [
            "sculpt: reaches sdl, which its [package] reaches does not list:"
            " sculpt -> mesher (sculpt.cone:2) -> sdl (mesher.cone:2)"]))
        manifest = self.root / "sculpt" / "congo.toml"
        manifest.write_text(manifest.read_text(encoding="utf-8").replace(
            'output = "library"', 'output = "library"\nreaches = ["sdl"]'), encoding="utf-8")
        self.assertEqual(self.static(), (0, ["static: ok, 3 packages"]))

    def test_a_listed_package_not_reached_fails(self):
        self.sdl()
        make(self.root, "plain")
        make(self.root, "stale", 'reaches = ["sdl"]')
        make(self.root, "light", 'reaches = ["plain"]', imports=["plain"])
        self.assertEqual(self.static(), (1, [
            "light: [package] reaches lists plain, which is not a heavy package: take it out",
            "stale: [package] reaches lists sdl, which its library does not reach: take it out"]))

    def test_every_import_is_read_gpu_folder_included_tests_and_examples_not(self):
        self.sdl()
        make(self.root, "plain")
        # two imports on one line, the second the heavy one
        make(self.root, "twice", src="import plain; import sdl;\n")
        make(self.root, "shader")
        (self.root / "shader" / "gpu").mkdir()
        (self.root / "shader" / "gpu" / "kernels.cone").write_text(
            "mod kernels;\nimport sdl;\n", encoding="utf-8")
        make(self.root, "demoonly")
        self.program("demoonly", "tests", "window", "sdl")
        self.program("demoonly", "examples", "clear", "sdl")
        code, lines = self.static()
        self.assertEqual(code, 1)
        self.assertEqual([line.split(",")[0] for line in lines],
                         ["shader: reaches sdl", "twice: reaches sdl"])
        self.assertIn("shader -> sdl (gpu/kernels.cone:2)", lines[0])
        self.assertIn("twice -> sdl (twice.cone:2)", lines[1])

    def test_loaders_are_heavy_and_the_systems_own_libraries_are_not(self):
        make(self.root, "vulkan", link='[link.linux]\nlibraries = ["dl"]\n')
        make(self.root, "sockets", link='[link.windows]\nlibraries = ["ws2_32", "ntdll"]\n')
        make(self.root, "binding", link='[link.linux]\nlibraries = ["frob"]\n')
        make(self.root, "user", imports=["vulkan", "sockets", "binding"])
        code, lines = self.static()
        self.assertEqual(code, 1)
        self.assertEqual([line.split(",")[0] for line in lines],
                         ["user: reaches binding", "user: reaches vulkan"])

    def test_a_report_folder_is_reported_and_never_fails(self):
        self.sdl()
        with tempfile.TemporaryDirectory() as other:
            make(Path(other), "game", imports=["sdl"])
            code, lines = self.static("--report", other)
        self.assertEqual(code, 0, lines)
        self.assertEqual(lines, [
            "report only: game: reaches sdl, which its [package] reaches does not list:"
            " game -> sdl (game.cone:2)", "static: ok, 2 packages"])

    def test_a_program_needing_a_lacked_library_is_named_and_its_package_still_runs(self):
        self.sdl()
        make(self.root, "window", 'reaches = ["sdl"]', imports=["sdl"])
        make(self.root, "sculpt")
        self.program("sculpt", "tests", "mesh", "sculpt")
        self.program("sculpt", "tests", "draw", "sculpt", "window")
        self.program("sculpt", "examples", "show", "window")
        lacks = self.root / "lacks.txt"
        lacks.write_text("SDL3\n", encoding="utf-8")
        out = run(self.root, "list", "--lacks", str(lacks)).stdout.splitlines()
        self.assertIn("sculpt run skips tests/draw (sdl), examples/show (sdl)", out)
        self.assertIn("window unverifiable needs SDL3, which the box lacks", out)
        self.assertEqual(run(self.root, "run", "--lacks", str(lacks)).stdout.split(), ["sculpt"])

    def test_the_repo_passes_its_own_static_check(self):
        out = run_limited([sys.executable, "-I", str(TOOL), "static"], LONG, capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout)


if __name__ == "__main__":
    unittest.main()
