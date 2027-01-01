#!/usr/bin/env python3
"""Congo's own checks: python tools/congo/test_congo.py

The header scan is checked on its own. Everything else runs congo.py as a user
would, in a fresh temporary folder with its own Congo home, against the
repository's conec (build it first: python test/run.py --build) and its
packages/. Every expected output below was worked out by hand from the source
it prints from, not copied from a run.
"""

from __future__ import annotations

import atexit
import contextlib
import faulthandler
import hashlib
import io
import json
import os
import re
import shutil
import subprocess as _real_subprocess
import sys
import tempfile
import textwrap
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import congo  # noqa: E402

# CONGO_EXE names a Congo executable to drive in place of congo.py: the Cone
# Congo, tools/congo/build/debug/congo.exe (README.md, "Congo in Cone"). Every
# scenario runs against either. The checks of congo.py's own functions run
# either way.
CONGO_EXE = os.environ.get("CONGO_EXE")
CONGO = [CONGO_EXE] if CONGO_EXE else [sys.executable, str(HERE / "congo.py")]
IS_WINDOWS = congo.IS_WINDOWS

# Each run of this file has a Congo home of its own (row 1489). Several suites
# run at once, in different worktrees or in the groups of one run (-j), and the
# default home, ~/.congo, holds msvc-env.json (Visual Studio's environment
# cache), config.toml and the caches: tests that fell back to it saw each
# other's writes, and a run could change the user's own. So before any test
# CONGO_HOME is a fresh folder, unique to this process and removed at exit; a
# test that sets CONGO_HOME itself sets a folder inside its own temporary
# folder and puts this one back afterwards. REAL_HOME is where Congo would have
# kept it, and REAL_HOME_BEFORE what stood there then: a test, and the end of
# the run (main, below), fail if a run changed it.
# (the groups of a -j run are children of this process and inherit its
# environment: CONGO_TEST_REAL_HOME keeps their answer the same)
REAL_HOME = Path(os.environ.get("CONGO_TEST_REAL_HOME")
                 or os.environ.get("CONGO_HOME") or Path.home() / ".congo")
# The default home, ~/.congo, is used by every other Congo on the machine (other
# lanes, the user), so a change there while this runs proves nothing about this
# run: the check of it is strict only when the caller names the home, as
# CONGO_HOME=<fresh folder> python test_congo.py, a folder nothing else uses.
STRICT_HOME = bool(os.environ.get("CONGO_TEST_REAL_HOME") and os.environ.get("CONGO_TEST_STRICT")
                   or os.environ.get("CONGO_HOME") and not os.environ.get("CONGO_TEST_REAL_HOME"))
if STRICT_HOME:
    os.environ["CONGO_TEST_STRICT"] = "1"
os.environ["CONGO_TEST_REAL_HOME"] = str(REAL_HOME)


def home_snapshot(home: Path) -> dict[str, int]:
    """The modification time of the home and of each entry directly in it (a
    file or folder added, removed or rewritten below it changes one of these),
    cheap even when the home holds thousands of cached files."""
    try:
        found = {".": home.stat().st_mtime_ns}
        for entry in os.scandir(home):
            found[entry.name] = entry.stat().st_mtime_ns
        return found
    except FileNotFoundError:
        return {}


REAL_HOME_BEFORE = home_snapshot(REAL_HOME)
RUN_HOME = Path(tempfile.mkdtemp(prefix="congo-test-home-")).resolve()
os.environ["CONGO_HOME"] = str(RUN_HOME)
atexit.register(shutil.rmtree, RUN_HOME, ignore_errors=True)


# A time limit on every test (row 1486). A scenario that stalls (a child congo, a
# compile, a linker waiting on something) fails in minutes, naming the test and
# the command, instead of holding a lane for hours.
#   * Every process this file starts goes through `subprocess` below, a shim of
#     the standard module whose run and Popen wait no longer than the test's
#     remaining time (or the caller's own timeout, if smaller), and on expiry
#     kill the whole process tree (taskkill /T /F on Windows, a process-group
#     kill elsewhere) and raise TestTimedOut, naming the test and the command.
#   * A hang with no child (pure Python) is caught by faulthandler's watchdog
#     timer, a little after the limit: it dumps every thread's stack, which
#     shows where the test stood, and ends the run.
# The limit is 600 s, or CONGO_TEST_TIMEOUT seconds when that is set: the tests run
# side by side, and on a busy machine a sound one has taken 295 s. A test or
# class that is legitimately longer says so with @time_limit(seconds); a value
# below CONGO_TEST_TIMEOUT is raised to it.
DEFAULT_TEST_LIMIT = int(os.environ.get("CONGO_TEST_TIMEOUT") or 600)
WATCHDOG_GRACE = 30     # seconds the watchdog waits beyond the limit


class TestTimedOut(AssertionError):
    """A test (or a process it started) ran past its time limit."""


def time_limit(seconds: int):
    """Mark a test, or every test of a class (and its setUpClass), as legitimately
    long: its limit is `seconds`, not the default."""
    def mark(target):
        target.congo_time_limit = seconds
        if isinstance(target, type) and "setUpClass" in vars(target):
            inner = vars(target)["setUpClass"].__func__

            def limited(cls):
                with limit_scope(f"{cls.__name__}.setUpClass", max(seconds, DEFAULT_TEST_LIMIT)):
                    inner(cls)
            target.setUpClass = classmethod(limited)
        return target
    return mark


_scope: list = []      # [(label, deadline, limit)], innermost last


@contextlib.contextmanager
def limit_scope(label: str, seconds: float):
    _scope.append((label, time.monotonic() + seconds, seconds))
    try:
        yield
    finally:
        _scope.pop()


def _timeout_for(caller: float | None) -> tuple[float | None, bool]:
    """(the timeout to wait with, whether it is the test's budget that ends the wait)."""
    if not _scope:      # a class's setUpClass, say: the default limit, unless the caller gives one
        return (caller, False) if caller is not None else (DEFAULT_TEST_LIMIT, True)
    _, deadline, _ = _scope[-1]
    remaining = max(deadline - time.monotonic(), 0.1)
    if caller is not None and caller < remaining:
        return caller, False
    return remaining, True


def _kill_tree(proc) -> None:
    if proc.poll() is not None:
        return
    try:
        if IS_WINDOWS:
            _real_subprocess.run(["taskkill", "/T", "/F", "/PID", str(proc.pid)],
                                 stdout=_real_subprocess.DEVNULL, stderr=_real_subprocess.DEVNULL)
        else:
            import signal
            os.killpg(proc.pid, signal.SIGKILL)
    except OSError:
        pass
    try:
        proc.kill()
    except OSError:
        pass


class TimedPopen(_real_subprocess.Popen):
    """Popen whose waits end at the test's time limit, killing the process tree."""

    def __init__(self, *args, **kw):
        if not IS_WINDOWS:
            kw.setdefault("start_new_session", True)    # so the group can be killed
        super().__init__(*args, **kw)

    def _expired(self) -> TestTimedOut:
        label, _, limit = _scope[-1] if _scope else ("outside a test", 0, DEFAULT_TEST_LIMIT)
        _kill_tree(self)
        return TestTimedOut(f"{label} ran past its {limit} s limit (CONGO_TEST_TIMEOUT); "
                            f"still running: {self.args!r}")

    def wait(self, timeout=None):
        eff, own = _timeout_for(timeout)
        try:
            return super().wait(eff)
        except _real_subprocess.TimeoutExpired:
            if not own:
                raise
            raise self._expired() from None

    def communicate(self, input=None, timeout=None):
        eff, own = _timeout_for(timeout)
        try:
            return super().communicate(input, eff)
        except _real_subprocess.TimeoutExpired:
            if not own:
                raise
            failure = self._expired()
            try:
                super().communicate(timeout=10)     # drain the pipes the kill closed
            except Exception:
                pass
            raise failure from None


def _timed_run(args, *, input=None, capture_output=False, timeout=None, check=False, **kw):
    """subprocess.run, with the test's time limit and a tree kill."""
    if capture_output:
        kw["stdout"] = kw["stderr"] = _real_subprocess.PIPE
    with TimedPopen(args, **kw) as proc:
        try:
            out, err = proc.communicate(input, timeout=timeout)
        except BaseException:
            _kill_tree(proc)
            raise
        code = proc.poll()
    if check and code:
        raise _real_subprocess.CalledProcessError(code, args, out, err)
    return _real_subprocess.CompletedProcess(args, code, out, err)


class _SubprocessShim:
    """The `subprocess` module with run and Popen replaced by the timed ones."""
    run = staticmethod(_timed_run)
    Popen = TimedPopen

    def __getattr__(self, name):
        return getattr(_real_subprocess, name)


subprocess = _SubprocessShim()


def _test_limit(test: unittest.TestCase) -> int:
    method = getattr(test, test._testMethodName, None)
    own = (getattr(method, "congo_time_limit", None)
           or getattr(type(test), "congo_time_limit", None) or DEFAULT_TEST_LIMIT)
    return max(own, DEFAULT_TEST_LIMIT)


_plain_run = unittest.TestCase.run


def _limited_run(self, result=None):
    limit = _test_limit(self)
    faulthandler.dump_traceback_later(limit + WATCHDOG_GRACE, exit=True)
    try:
        with limit_scope(self.id(), limit):
            return _plain_run(self, result)
    finally:
        faulthandler.cancel_dump_traceback_later()


unittest.TestCase.run = _limited_run


def compiler_folder(env: dict[str, str], default: Path | None = None) -> str:
    """The folder a lone file's build keeps for the compiler the environment
    names (else the repository's): the first 8 hex digits of conec's content hash."""
    named = env.get("CONEC")
    return congo.tool_hash(Path(named) if named else default or congo.REPO_CONEC)[:8]


def lone_out(test, stem: str, mode: str = "debug") -> Path:
    """Where the lone file named <stem>-<hash> built into: lone/<stem>-<hash>/<c8>/<mode>."""
    root = next((test.root / "home" / "lone").glob(f"{stem}-*"))
    return root / compiler_folder(test.env) / mode


def write(path: Path, text: str) -> None:
    """Write a test's file. A manifest that names no [package] os claims Windows and Linux, so 'congo test'
    would skip a test's own package on macOS: there, it is written claiming macOS too."""
    path.parent.mkdir(parents=True, exist_ok=True)
    text = textwrap.dedent(text).lstrip("\n")
    if congo.HOST_OS == "macos" and path.name == "congo.toml" and not re.search(r"^os\s*=", text, re.M):
        text = re.sub(r"^\[package\][^\n]*\n", lambda m: m.group(0) + 'os = ["windows", "linux", "macos"]\n',
                      text, count=1, flags=re.M)
    path.write_text(text, encoding="utf-8")


class ChangedDuringBuild(unittest.TestCase):
    """A package's source changes after Congo scanned it (a merge into the folder
    a long build reads its packages from). The description is written from the
    scan, so the compile would run on a source that imports what the description
    does not provide: Congo refuses with a message that says so, rather than
    conec's 'build description provides nothing' (row 1537)."""
    def package(self, tmp: str, header: str):
        root = Path(tmp) / "env"
        write(root / "src" / "env.cone", header + "\nlet x: Int;\n")
        pkg = congo.Package("env", "0.1.0", "library", root, root / "src" / "env.cone")
        return pkg, congo.scan_package(pkg)

    def test_an_import_added_since_the_scan_is_refused_by_name(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg, tree = self.package(tmp, "mod env;\nimport libc;\n")
            congo.check_scan_current(pkg, tree)
            write(pkg.src, "mod env;\nimport libc;\nimport path use Path;\nlet x: Int;\n")
            with self.assertRaises(congo.CongoError) as caught:
                congo.check_scan_current(pkg, tree)
            self.assertIn("changed since Congo read it", str(caught.exception))
            self.assertIn("env", str(caught.exception))


class HeaderScan(unittest.TestCase):
    def scan(self, text: str) -> congo.Header:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "f.cone"
            write(path, text)
            return congo.scan_header(path)

    def test_comments_then_mod_then_imports_then_stop(self):
        header = self.scan("""
            // a line comment
            /* a block /* nested */ comment
               over lines */
            mod prog extends base is Shell use {run, stop};
            import stdio use *;
            pub import geometry use Point as P, Line;
            import "../q/q";
            import libc as clib use EDOM;
            fn main() {}
            import late;
            """)
        self.assertEqual(header.mod, "prog")
        self.assertEqual([i.written for i in header.imports],
                         ["stdio", "geometry", '"../q/q"', "libc"])
        self.assertEqual([i.line for i in header.imports], [5, 6, 7, 8])

    def test_extends_is_read_from_the_mod_line(self):
        header = self.scan("mod tower extends plinth is Shell;\nimport stdio;")
        self.assertEqual(header.mod, "tower")
        self.assertEqual((header.extends.name, header.extends.line), ("plinth", 1))
        self.assertEqual([i.name for i in header.imports], ["stdio"])
        self.assertIsNone(self.scan("mod plain use run;").extends)

    def test_c_named_and_pub_mod_lines(self):
        header = self.scan('mod @c("SDL_") sdl;\nimport a;')
        self.assertEqual((header.mod, header.c), ("sdl", True))
        self.assertEqual([i.name for i in header.imports], ["a"])
        self.assertTrue(self.scan("mod @c(system) win;").c)
        self.assertTrue(self.scan("mod @c k32;").c)
        header = self.scan("pub mod lexer;\nimport tokens;")
        self.assertEqual((header.mod, header.c), ("lexer", False))

    def test_a_generic_mod_line(self):
        header = self.scan("pub mod stack[T, U] extends base;\nimport seq;")
        self.assertEqual(header.mod, "stack")
        self.assertEqual(header.extends.name, "base")
        self.assertEqual([i.name for i in header.imports], ["seq"])

    def test_a_mod_trait_is_not_a_mod_line(self):
        header = self.scan("mod trait Shell {\n  fn run();\n}\nimport stdio;")
        self.assertIsNone(header.mod)
        self.assertEqual(header.imports, [])

    def test_no_mod_line(self):
        header = self.scan("import stdio use *;\nimport q;\n\nfn main() {}")
        self.assertIsNone(header.mod)
        self.assertEqual([i.name for i in header.imports], ["stdio", "q"])


class ErrLines(unittest.TestCase):
    """An expected-stderr (.err) comparison ignores :LINE after a file the test
    does not own, in congo.py and in the compiler suite's test/run.py alike."""

    def setUp(self):
        import importlib.util
        spec = importlib.util.spec_from_file_location("cone_suite_run", congo.REPO / "test" / "run.py")
        self.suite = importlib.util.module_from_spec(spec)
        sys.modules["cone_suite_run"] = self.suite
        spec.loader.exec_module(self.suite)
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name).resolve()
        (self.dir / "mine.cone").write_text("", encoding="utf-8")

    def tearDown(self):
        self.tmp.cleanup()

    def same(self, want: str, got: str) -> bool:
        a = congo.without_foreign_lines([want], self.dir) == congo.without_foreign_lines([got], self.dir)
        b = (self.suite.without_foreign_lines(want, self.dir)
             == self.suite.without_foreign_lines(got, self.dir))
        self.assertEqual(a, b)
        return a

    def test_another_files_line_may_differ(self):
        self.assertTrue(self.same("panic at bufpool.cone:652: boom", "panic at bufpool.cone:700: boom"))
        self.assertTrue(self.same("panic at a.c:3:9: boom", "panic at a.c:40: boom"))

    def test_the_message_or_the_file_must_still_match(self):
        self.assertFalse(self.same("panic at bufpool.cone:652: boom", "panic at bufpool.cone:652: bang"))
        self.assertFalse(self.same("panic at bufpool.cone:652: boom", "panic at pool.cone:652: boom"))

    def test_the_tests_own_file_keeps_its_line(self):
        self.assertFalse(self.same("panic at mine.cone:5: boom", "panic at mine.cone:6: boom"))
        self.assertTrue(self.same("panic at mine.cone:5: boom", "panic at mine.cone:5: boom"))


class LibraryNoise(unittest.TestCase):
    """A library package's warnings are not shown in another project's build,
    and a package that names its systems is refused on another one."""

    SAID = ["Warning 3009: 's' is never returned",
            " --> pub fn f(s: &str) &str {",
            "                  ^--- C:/x/fields.cone:41:23",
            "Error 1130: bad",
            " --> mod get;"]

    def test_warnings_go_and_errors_stay(self):
        self.assertEqual(congo.without_warnings(self.SAID), self.SAID[3:])

    def test_a_package_of_the_library_is_not_the_project(self):
        lib = congo.REPO_PACKAGES / "tls"
        pkg = congo.Package("tls", "0.1.0", "library", lib, lib / "src" / "tls.cone")
        mine = congo.Package("mine", "0.1.0", "executable", Path(tempfile.gettempdir()) / "mine",
                             Path("x.cone"))
        self.assertTrue(congo.in_library(pkg))
        self.assertFalse(congo.in_library(mine))

    def test_a_package_is_refused_on_a_system_it_does_not_claim(self):
        pkg = congo.read_manifest(congo.REPO_PACKAGES / "sdl" / "congo.toml")
        with self.assertRaises(congo.CongoError) as caught:
            congo.refuse_host(pkg, "linux")
        self.assertIn("sdl runs on Windows and macOS only", str(caught.exception))
        congo.refuse_host(pkg, "windows")
        congo.refuse_host(pkg, "macos")


class NotNames(unittest.TestCase):
    def test_the_words_that_cannot_name_a_module_are_the_compilers(self):
        # Every keyAdd in the lexer but an attribute's, which no file or folder
        # name can spell; and every permission corelib makes
        lexer = (congo.REPO / "compiler" / "c" / "parser" / "lexer.c").read_text()
        added = re.findall(r'keyAdd\("([a-z0-9_]+)", *(\w+)\)', lexer)
        self.assertEqual(congo.KEYWORDS, {w for w, tok in added if tok != "ReservedToken"})
        self.assertEqual(congo.RESERVED, {w for w, tok in added if tok == "ReservedToken"})
        corelib = (congo.REPO / "compiler" / "c" / "corelib" / "corelib.c").read_text()
        self.assertEqual(congo.PERMISSIONS,
                         set(re.findall(r'newPermNodeStr\("(\w+)"', corelib)))
        # The Cone Congo keeps the same three lists, in src/header.cone
        header = (HERE / "src" / "header.cone").read_text(encoding="utf-8")
        lists = {name: set(words.split()) for name, words in
                 re.findall(r'fn (is\w+)\(w: &str\) bool \{\s*inWords\(w, "([^"]*)"\)', header)}
        self.assertEqual(lists, {"isKeyword": congo.KEYWORDS, "isReserved": congo.RESERVED,
                                 "isPermission": congo.PERMISSIONS})
        self.assertIsNone(congo.name_fault("usecheck"))
        self.assertIn("keyword", congo.name_fault("use"))
        self.assertIn("reserved", congo.name_fault("catch"))
        self.assertIn("permission", congo.name_fault("mut"))
        self.assertIn("keyword", congo.name_fault("let"))
        self.assertIn("keyword", congo.name_fault("var"))
        self.assertIn("not a Cone name", congo.name_fault("two-words"))


@unittest.skipUnless(IS_WINDOWS, "the loader's dialogs are Windows'")
class ErrorMode(unittest.TestCase):
    """A program that cannot find a DLL ends with a status; it never stops at
    the loader's modal dialog on the desktop. Only the error mode is checked
    here, never a program that is missing a DLL, which would show the dialog
    were the mode wrong (RuntimeLibraries runs one, once the mode is shown to
    be set)."""

    SEM_FAILCRITICALERRORS, SEM_NOOPENFILEERRORBOX = 0x1, 0x8000
    PRINT_MODE = "import ctypes; print(ctypes.WinDLL('kernel32').GetErrorMode())"

    def test_congo_sets_the_error_mode_its_children_inherit(self):
        wanted = self.SEM_FAILCRITICALERRORS | self.SEM_NOOPENFILEERRORBOX
        # Congo's main, started from a parent whose mode is nothing (as a
        # plain console's is, whatever the machine running this test has set),
        # then what a child it starts reports of its own mode
        code = ("import sys, ctypes; sys.path.insert(0, sys.argv[1]); import congo, subprocess\n"
                "ctypes.WinDLL('kernel32').SetErrorMode(0)\n"
                "try: congo.main(['new', '--help'])\n"
                "except SystemExit: pass\n"
                "print(subprocess.run([sys.executable, '-c', sys.argv[2]],"
                " capture_output=True, text=True).stdout.strip())\n")
        ran = subprocess.run([sys.executable, "-c", code, str(HERE), self.PRINT_MODE],
                             capture_output=True, text=True, env=dict(os.environ, PYTHONPATH=""))
        inherited = int(ran.stdout.strip().splitlines()[-1])
        self.assertEqual(inherited & wanted, wanted, ran.stdout + ran.stderr)

    def test_an_exit_status_of_a_missing_dll_is_named(self):
        exe = Path(tempfile.gettempdir()) / "prog.exe"
        self.assertEqual(congo.dll_note(0xC0000135, exe),
                         f"\n{exe} could not start: a DLL it needs was not found (0xC0000135)")
        self.assertEqual(congo.dll_note(3221225781, exe), congo.dll_note(0xC0000135, exe))
        self.assertEqual(congo.dll_note(0, exe), "")
        self.assertEqual(congo.dll_note(None, exe), "")
        self.assertEqual(congo.dll_note(0xC0000409, exe), "")


@unittest.skipUnless(IS_WINDOWS, "an inherited Visual Studio environment is Windows'")
class InheritedLinker(unittest.TestCase):
    """Which inherited link.exe links for x64, and what LIB keeps when Congo
    takes vcvars64.bat's environment instead. The folders are as Visual Studio
    2022's Developer Command Prompt sets them."""
    MSVC = r"C:\VS\VC\Tools\MSVC\14.42.34433"

    def test_the_linkers_folder_names_its_target(self):
        target = congo.msvc_target
        self.assertEqual(target(self.MSVC + r"\bin\HostX86\x86\link.exe", {}), "x86")
        self.assertEqual(target(self.MSVC + r"\bin\Hostx64\x64\link.exe", {}), "x64")
        self.assertEqual(target(self.MSVC + r"\bin\HostX86\x64\link.exe", {}), "x64")
        # The folder is the linker that would run, whatever the variable says
        self.assertEqual(target(self.MSVC + r"\bin\HostX86\x86\link.exe",
                                {"VSCMD_ARG_TGT_ARCH": "x64"}), "x86")

    def test_else_the_environment_names_it(self):
        self.assertEqual(congo.msvc_target(r"C:\tools\link.exe",
                                           {"VSCMD_ARG_TGT_ARCH": "x86"}), "x86")
        self.assertIsNone(congo.msvc_target(r"C:\tools\link.exe", {}))

    def test_lib_keeps_the_users_folders_and_drops_visual_studios(self):
        kits = r"C:\Program Files (x86)\Windows Kits\10"
        env = {"VSINSTALLDIR": "C:\\VS\\", "WINDOWSSDKDIR": kits + "\\",
               "LIB": ";".join([r"C:\libs\SDL2\lib\x64", self.MSVC + r"\ATLMFC\lib\x86",
                                self.MSVC + r"\lib\x86", kits + r"\lib\10.0.22621.0\ucrt\x86",
                                kits + r"\\lib\10.0.22621.0\\um\x86", r"C:\mine", ""]),
               "PATH": self.MSVC + r"\bin\HostX86\x86"}
        cleaned = congo.without_vs_libs(env)
        self.assertEqual(cleaned["LIB"], r"C:\libs\SDL2\lib\x64;C:\mine")
        self.assertEqual(cleaned["PATH"], env["PATH"])
        # A folder merely beginning with Visual Studio's name is the user's
        self.assertEqual(congo.without_vs_libs({"VSINSTALLDIR": r"C:\VS",
                                                "LIB": r"C:\VS2;C:\VS\lib"})["LIB"],
                         r"C:\VS2")

    def test_set_output_replaces_a_variable_in_any_spelling(self):
        # A Command Prompt's set prints Path, where os.environ spells it PATH
        env = congo.with_set_output({"PATH": r"C:\old", "LIB": r"C:\mine"},
                                    "Path=C:\\new;C:\\old\nVSCMD_VER=17.12.0\n")
        self.assertEqual(env, {"PATH": r"C:\new;C:\old", "LIB": r"C:\mine",
                               "VSCMD_VER": "17.12.0"})

    def test_no_linker_says_what_ran_and_where_it_looked(self):
        text = congo.Linker.no_linker(
            r"C:\Git\usr\bin\link.exe", r"C:\a;C:\Git\usr\bin",
            (r"C:\VS\vcvars64.bat", "banner\n[ERROR:vcvars.bat] Toolset directory not found\n"))
        self.assertEqual(text.splitlines()[1:], [
            r"the link.exe found, C:\Git\usr\bin\link.exe, is not Microsoft's",
            r"ran C:\VS\vcvars64.bat, which printed (the end of it):",
            "    banner", "    [ERROR:vcvars.bat] Toolset directory not found",
            "searched for link.exe in PATH's folders:", r"    C:\a", r"    C:\Git\usr\bin"])

    def test_require_linker_names_the_build_tools_when_none_is_found(self):
        from unittest import mock
        with mock.patch.object(congo, "IS_WINDOWS", True), \
                mock.patch.object(congo.shutil, "which", return_value=None):
            with self.assertRaises(congo.CongoError) as caught:
                congo.require_linker(find=lambda: None)
            print(caught.exception)
            self.assertIn("Build Tools", str(caught.exception))
            self.assertIn("https://aka.ms/vs/17/release/vs_BuildTools.exe", str(caught.exception))
            congo.require_linker(find=lambda: r"C:\VS\vcvars64.bat")   # found: no error

    def test_congo_test_stops_with_the_build_tools_message_before_compiling(self):
        from types import SimpleNamespace
        from unittest import mock
        pkg = SimpleNamespace(label=lambda: "demo 1.0", root=Path("demo"))
        with mock.patch.object(congo, "IS_WINDOWS", True), \
                mock.patch.object(congo.shutil, "which", return_value=None), \
                mock.patch.object(congo, "find_vcvars", return_value=None), \
                mock.patch.object(congo, "open_registry") as opened:
            with self.assertRaises(congo.CongoError) as caught:
                congo.prepare_package(pkg, "debug", None, congo.Tally())
        print(caught.exception)
        self.assertIn("Build Tools", str(caught.exception))
        opened.assert_not_called()

    def test_vcvars64_keeps_what_lib_lists_behind_its_own(self):
        mine = str(Path(tempfile.gettempdir()) / "congo-own-libs")
        base = {k: v for k, v in os.environ.items() if k.upper() != "LIB"}
        lib = congo.env_value(congo.Linker.vs_environment({**base, "LIB": mine}), "LIB")
        entries = [e for e in lib.split(";") if e]
        self.assertEqual(entries[-1], mine)
        self.assertTrue(entries[0].lower().endswith("x64"), entries[0])


class Sanitize(unittest.TestCase):
    """--sanitize=<kind>: on conec's command line (so in every compile's key),
    in the shared build folder's name, and refused where it cannot link."""

    def command_under(self, kind):
        saved = congo.SANITIZE[0]
        congo.SANITIZE[0] = kind
        try:
            command = congo.conec_command(["conec", "-o", "out", "pkg.cone"])
            folder = congo.shared_folder(congo.Path("root"), "debug")
        finally:
            congo.SANITIZE[0] = saved
        return command, folder

    def test_the_kind_is_on_conecs_command_line(self):
        command, _ = self.command_under("address")
        self.assertIn("--sanitize=address", command)
        self.assertNotIn("--sanitize=address", self.command_under(None)[0])

    def test_the_cache_key_differs_by_kind(self):
        keys = set()
        for kind in (None, *congo.SANITIZE_KINDS):
            command, _ = self.command_under(kind)
            keys.add(congo.key_of(["command " + congo.json.dumps(command)]))
        self.assertEqual(len(keys), 4)

    def test_the_shared_build_folder_differs_by_kind(self):
        folders = {self.command_under(kind)[1] for kind in (None, *congo.SANITIZE_KINDS)}
        self.assertEqual(len(folders), 4)

    def test_windows_refuses_with_linux_only_for_now(self):
        self.assertEqual(congo.sanitize_refusal("address", "windows"), "--sanitize is Linux only for now")
        self.assertIsNone(congo.sanitize_refusal("address", "linux"))
        self.assertIsNone(congo.sanitize_refusal(None, "windows"))

    def test_the_command_line_refuses_on_windows(self):
        if congo.HOST_OS == "linux":
            self.skipTest("Linux takes --sanitize")
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            status = congo.main(["build", "--sanitize=address"])
        self.assertEqual(status, 1)
        self.assertIn("Linux only for now", err.getvalue())

    def test_an_unknown_kind_is_refused(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err), self.assertRaises(SystemExit):
            congo.parse_args(["build", "--sanitize=bogus"])
        self.assertIn("address", err.getvalue())


class LtoDecision(unittest.TestCase):
    """Covers tools/congo/congo.py, lto_wanted: whether a build optimises
    across its packages. A sanitizer build does not unless told (only Linux
    can run one, so the decision is checked here on every system)."""

    def test_the_table(self):
        for command, release, lto, no_lto, sanitize, wanted in (
                ("build", True, False, False, None, True),
                ("run", True, False, False, None, True),
                ("test", True, False, False, None, False),
                ("layout", True, False, False, None, False),
                ("bench", True, False, False, None, False),
                ("check", True, False, False, None, False),
                ("build", True, False, False, "address", False),
                ("run", True, False, False, "thread", False),
                ("build", True, True, False, "address", True),
                ("test", True, True, False, None, True),
                ("build", True, False, True, None, False),
                ("build", False, False, False, None, False),
                ("build", False, False, True, None, False)):
            with self.subTest(command=command, release=release, lto=lto, no_lto=no_lto,
                              sanitize=sanitize):
                self.assertEqual(congo.lto_wanted(command, release, lto, no_lto, sanitize), wanted)


class Scenarios(unittest.TestCase):
    """Congo run as a command, in a temporary folder."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name).resolve()
        self.env = dict(os.environ, CONGO_HOME=str(self.root / "home"))
        self.env.pop("CONEC", None)
        self.env.pop("CONESTD", None)   # a test names its own compiler and library

    def tearDown(self):
        self.tmp.cleanup()

    def congo(self, *args: str, cwd: Path, ok: bool = True) -> subprocess.CompletedProcess:
        run = subprocess.run([*CONGO, *args], cwd=cwd, env=self.env,
                             capture_output=True, text=True)
        if ok and run.returncode != 0:
            self.fail(f"congo {' '.join(args)} failed ({run.returncode}):\n"
                      f"{run.stdout}{run.stderr}")
        return run

    def program_output(self, run: subprocess.CompletedProcess) -> str:
        """What the program printed: everything after Congo's 'Running' line."""
        lines = run.stdout.splitlines()
        at = next(i for i, line in enumerate(lines) if line.strip().startswith("Running"))
        return "\n".join(lines[at + 1:]) + "\n"

    def registry(self, *folders: Path) -> None:
        listed = ", ".join(f'"{f.as_posix()}"' for f in folders)
        write(self.root / "home" / "config.toml", f"[registry]\nfolders = [{listed}]\n")

    def test_init_makes_a_package_of_an_existing_folder(self):
        folder = self.root / "already_here"
        write(folder / "notes.txt", "kept\n")
        self.congo("init", cwd=folder)
        self.assertTrue((folder / "congo.toml").is_file())
        self.assertIn('name = "already_here"', (folder / "congo.toml").read_text())
        self.assertTrue((folder / "src" / "already_here.cone").is_file())
        self.assertTrue((folder / "tests").is_dir())
        self.assertEqual((folder / "notes.txt").read_text(), "kept\n")
        # A second init refuses, and leaves the manifest as it is
        again = self.congo("init", cwd=folder, ok=False)
        self.assertNotEqual(again.returncode, 0)
        self.assertIn("exists already", again.stderr)
        # A name is given, and a source file of that name is not overwritten
        other = self.root / "other"
        write(other / "src" / "mine.cone", "// mine\n")
        self.congo("init", "mine", "--lib", cwd=other)
        self.assertEqual((other / "src" / "mine.cone").read_text(), "// mine\n")
        self.assertIn('output = "library"', (other / "congo.toml").read_text())
        # A folder name that is no package name needs a name
        bad = self.root / "9 bad folder"
        bad.mkdir()
        self.assertNotEqual(self.congo("init", cwd=bad, ok=False).returncode, 0)

    def test_run_example(self):
        self.congo("new", "demo", cwd=self.root)
        pkg = self.root / "demo"
        # No examples folder: the list says so
        none = self.congo("run", "--example", cwd=pkg, ok=False)
        self.assertNotEqual(none.returncode, 0)
        self.assertIn("no examples", none.stderr)
        source = (pkg / "src" / "demo.cone").read_text()
        for name in ("first", "second"):
            write(pkg / "examples" / f"{name}.cone",
                  source.replace("mod demo;", f"mod {name};")
                  .replace("Hello, world!", f"from {name}"))
        listed = self.congo("run", "--example", cwd=pkg)
        self.assertEqual(listed.stdout.splitlines(), ["examples of demo:", "  first", "  second"])
        run = self.congo("run", "--example", "second", cwd=pkg)
        self.assertEqual(self.program_output(run), "from second\n")
        run = self.congo("run", "--example", "first.cone", cwd=pkg)
        self.assertEqual(self.program_output(run), "from first\n")
        missing = self.congo("run", "--example", "third", cwd=pkg, ok=False)
        self.assertNotEqual(missing.returncode, 0)
        self.assertIn("no example 'third' (examples: first, second)", missing.stderr)
        both = self.congo("run", "--example", "first", "x.cone", cwd=pkg, ok=False)
        self.assertNotEqual(both.returncode, 0)

    def test_a_missing_ngtcp2_says_what_to_run(self):
        self.congo("new", "needs", cwd=self.root)
        pkg = self.root / "needs"
        # A library that exists nowhere, its name holding "ngtcp2": the link fails
        # whether or not the machine has the real ngtcp2 (a gate puts deps/ngtcp2 on LIB)
        with open(pkg / "congo.toml", "a", encoding="utf-8") as manifest:
            manifest.write('\n[link]\nlibraries = ["ngtcp2_no_such_library"]\n')
        run = self.congo("build", cwd=pkg, ok=False)
        self.assertNotEqual(run.returncode, 0)
        self.assertIn("link failed", run.stderr)
        self.assertIn("quic needs deps: run tools/deps/fetch.py openssl-headers +"
                      " tools/deps/build_ngtcp2.py", run.stderr)

    def test_new_then_run(self):
        self.congo("new", "hello", cwd=self.root)
        pkg = self.root / "hello"
        self.assertTrue((pkg / "congo.toml").is_file())
        self.assertTrue((pkg / "src" / "hello.cone").is_file())
        self.assertTrue((pkg / "tests").is_dir())
        run = self.congo("run", cwd=pkg)
        # The template prints one line, through stdio's own object
        self.assertEqual(self.program_output(run), "Hello, world!\n")
        out = pkg / "build" / "debug"
        for name in ("core", "stdio", "hello"):
            self.assertTrue((out / f"{name}.conebuild").is_file(), name)
            self.assertTrue((out / f"{name}{congo.OBJ_EXT}").is_file(), name)
        # core and stdio each compiled alone, as libraries, and each compile
        # generated its include file beside its object
        for name in ("core", "stdio"):
            generated = (out / f"{name}.cone").read_text()
            self.assertTrue(generated.startswith(
                f"// Generated by conec: the include file of package {name}"), name)
        self.assertIn("pub extern let print: IOStream;", (out / "stdio.cone").read_text())
        # stdio's description lists stdio's source, and names core's generated
        # include file, where the prelude is loaded from
        stdio_desc = (out / "stdio.conebuild").read_text()
        self.assertIn("output: library", stdio_desc)
        self.assertIn("packages/stdio/src/stdio.cone", stdio_desc)
        self.assertRegex(stdio_desc, r'import core: ".*/hello/build/debug/core\.cone"')
        # core's own description names no prelude: core is the prelude
        self.assertNotIn("import core", (out / "core.conebuild").read_text())
        # The program is compiled against the generated include files, core's
        # and stdio's, never against a file at a package's root
        hello_desc = (out / "hello.conebuild").read_text()
        self.assertIn("output: executable", hello_desc)
        self.assertRegex(hello_desc, r'\nimport core: ".*/hello/build/debug/core\.cone"\n')
        self.assertRegex(hello_desc, r'\nimport stdio: ".*/hello/build/debug/stdio\.cone"\n')
        self.assertRegex(hello_desc[hello_desc.index("hello: {"):],
                         r'import stdio: ".*/hello/build/debug/stdio\.cone"')
        self.assertNotIn("packages/stdio/stdio.cone", hello_desc)
        self.assertNotIn("warning", run.stderr)
        # From a subfolder too: the manifest is found by walking up
        run = self.congo("run", cwd=pkg / "src")
        self.assertEqual(self.program_output(run), "Hello, world!\n")
        # clean removes the build folder, the generated include files with it
        self.congo("clean", cwd=pkg)
        self.assertFalse((pkg / "build").exists())

    def test_check_reports_errors_and_writes_nothing_for_the_package(self):
        self.congo("new", "app", cwd=self.root)
        pkg = self.root / "app"
        out = pkg / "build" / "debug"
        run = self.congo("check", cwd=pkg)
        self.assertIn("Checked", run.stdout)
        self.assertNotIn("Linking", run.stdout)
        # What it imports was built; the package itself left no object or include file
        for name in ("core", "stdio"):
            self.assertTrue((out / f"{name}{congo.OBJ_EXT}").is_file(), name)
        self.assertFalse((out / f"app{congo.OBJ_EXT}").exists())
        self.assertFalse((out / "app.cone").exists())
        self.assertFalse((out / f"app{congo.EXE_EXT}").exists())
        # An error is reported and the command fails, as a build's does
        good = (pkg / "src" / "app.cone").read_text()
        write(pkg / "src" / "app.cone", good.replace("Hello, world!", "Hello") + "\nlet bad: i32 = \"no\";\n")
        run = self.congo("check", cwd=pkg, ok=False)
        self.assertEqual(run.returncode, 1)
        self.assertIn("could not check app", run.stdout + run.stderr)
        self.assertFalse((out / f"app{congo.OBJ_EXT}").exists())
        built = self.congo("build", cwd=pkg, ok=False)
        self.assertEqual(built.returncode, 1)

    def test_doc_writes_json_and_html_for_a_two_module_package(self):
        """'congo doc' (row 1456): conec --docs's JSON for the package, as the
        golden file holds it, and a page of it with the summary of what is missing"""
        self.congo("new", "app", cwd=self.root)
        pkg = self.root / "app"
        write(pkg / "src" / "app.cone", """
            //! A small app.
            //!
            //! Its **guide** is here.

            mod app;
            import stdio;

            // A plain comment is not a doc.
            fn helper() i32 { 1i32 }

            /// Runs the app.
            ///
            /// Say more here.
            pub fn main() i32 {
              stdio.printStr("hi\\n");
              twice.of(2i64);
              0i32
            }
            """)
        write(pkg / "src" / "twice.cone", """
            //! Doubles numbers.

            mod twice;

            /// Doubles `n`.
            pub fn of(n: i64) i64 {
              n + n
            }

            pub fn undocumented() {}
            """)
        run = self.congo("doc", cwd=pkg)
        self.assertIn("Missing docs", run.stdout)
        data = json.loads((pkg / "build" / "doc" / "app.json").read_text(encoding="utf-8"))
        for entry in data["modules"] + data["items"]:
            entry["file"] = Path(entry["file"]).name
        golden = json.loads((Path(__file__).parent / "golden" / "doc_two_modules.json").read_text(encoding="utf-8"))
        self.assertEqual(data, golden)
        page = (pkg / "build" / "doc" / "app.html").read_text(encoding="utf-8")
        self.assertIn("<strong>guide</strong>", page)
        self.assertIn("<code>n</code>", page)
        self.assertLess(page.index("A small app."), page.index("Runs the app."))

    def test_doc_does_not_count_compiler_generated_items_as_missing(self):
        # An enum that is Serialize and Deserialize gets serialize and
        # deserialize from the compiler, with no source line to document
        self.congo("new", "app", cwd=self.root)
        pkg = self.root / "app"
        write(pkg / "src" / "app.cone", """
            //! A small app.

            mod app;

            /// Which way.
            pub enum Way is Serialize, Deserialize[Way] {
              /// Up.
              Up,
              /// Down.
              Down
            }

            /// Runs the app.
            pub fn main() i32 {
              0i32
            }
            """)
        run = self.congo("doc", cwd=pkg)
        data = json.loads((pkg / "build" / "doc" / "app.json").read_text(encoding="utf-8"))
        generated = [i for i in data["items"] if i["file"].startswith("<")]
        self.assertTrue(generated, "the compiler supplies no items to leave out")
        self.assertTrue(all(i["doc"] == "" for i in generated))
        lines = [l.split() for l in run.stdout.splitlines() if l.startswith("  ")]
        self.assertEqual([l for l in lines if l[0] == "all"], [["all", "4", "/", "0"]])

    def test_doc_takes_a_doc_on_every_enum_variant(self):
        # The variants of one comma list each have a '///', and none is
        # warned as stray; a variant with none is counted as missing
        self.congo("new", "app", cwd=self.root)
        pkg = self.root / "app"
        write(pkg / "src" / "app.cone", """
            //! A small app.

            mod app;

            /// Which way.
            pub enum Way: u32 {
              /// Up.
              Up = 0,
              /// Down.
              Down = 1,
              Left = 2,
              /// Right.
              Right = 3
            }

            /// Runs the app.
            pub fn main() i32 {
              0i32
            }
            """)
        run = self.congo("doc", cwd=pkg)
        self.assertNotIn("3011", run.stdout + run.stderr)
        data = json.loads((pkg / "build" / "doc" / "app.json").read_text(encoding="utf-8"))
        docs = {i["name"]: i["doc"] for i in data["items"] if i["kind"] == "variant"}
        self.assertEqual(docs, {"Up": "Up.", "Down": "Down.", "Left": "", "Right": "Right."})
        lines = [l.split() for l in run.stdout.splitlines() if l.startswith("  ")]
        self.assertEqual([l for l in lines if l[0] == "variant"], [["variant", "3", "/", "1"]])

    def test_check_of_a_package_with_a_library_dependency(self):
        shelf = self.root / "reg" / "shelf"
        self.congo("new", "shelf", str(shelf), "--lib", cwd=self.root)
        write(shelf / "src" / "shelf.cone", """
            mod shelf;

            pub fn twice(n: i64) i64 {
              n * 2i64
            }
            """)
        self.registry(self.root / "reg")
        self.congo("new", "app", cwd=self.root)
        pkg = self.root / "app"
        write(pkg / "src" / "app.cone", """
            mod app;

            import stdio use *;
            import shelf;

            fn main() i32 {
              printInt(shelf.twice(21i64));
              0i32
            }
            """)
        run = self.congo("check", cwd=pkg)
        self.assertIn("Checked", run.stdout)
        out = pkg / "build" / "debug"
        self.assertTrue((out / f"shelf{congo.OBJ_EXT}").is_file())
        self.assertTrue((out / "shelf.cone").is_file())
        self.assertFalse((out / f"app{congo.OBJ_EXT}").exists())
        # A use of the library its include file does not satisfy is found
        write(pkg / "src" / "app.cone", """
            mod app;

            import stdio use *;
            import shelf;

            fn main() i32 {
              printInt(shelf.twice("x"));
              0i32
            }
            """)
        run = self.congo("check", cwd=pkg, ok=False)
        self.assertEqual(run.returncode, 1)

    def test_an_import_renamed_with_as(self):
        # 'import x as y' names the package x, which is what Congo reads: the
        # rename and the clause after it are the compiler's. A sister imported
        # under another name is found as she is under her own
        self.congo("new", "renamed", cwd=self.root)
        pkg = self.root / "renamed"
        write(pkg / "src" / "renamed.cone", """
            mod renamed;

            import stdio as io use printStr;

            fn main() i32 {
              printStr("sum = ");
              io.printInt(twice.of(21i64));
              printStr("\\n");
              0i32
            }
            """)
        write(pkg / "src" / "twice" / "twice.cone", """
            mod twice;

            import helper as h;

            pub fn of(n: i64) i64 {
              h.add(n, n)
            }
            """)
        write(pkg / "src" / "helper" / "helper.cone", """
            mod helper;

            pub fn add(a: i64, b: i64) i64 {
              a + b
            }
            """)
        run = self.congo("run", cwd=pkg)
        self.assertEqual(self.program_output(run), "sum = 42\n")

    def test_a_package_with_submodules_importing_stdio(self):
        self.congo("new", "show", cwd=self.root)
        pkg = self.root / "show"
        write(pkg / "src" / "show.cone", """
            // The root: its own file, one organisational file, a one-file module
            // and a folder module, each of which prints through stdio
            mod show;

            import stdio use *;

            fn main() i32 {
              print <- "sum = ";
              print <- 19i64 + 23i64;
              print <- "\\n";
              let half = 7.0 / 2.0;
              print <- "half = ";
              print <- half;
              print <- "\\n";
              print <- "big = ";
              print <- 3000000000u64;
              print <- "\\n";
              printInt(-5i64);
              printStr("\\n");
              fmt.line("twice", twice.of(21i64));
              fmt.line("tripled", tripled(5i64));
              0i32
            }
            """)
        write(pkg / "src" / "util" / "extra.cone", """
            fn tripled(n: i64) i64 {
              n * 3i64
            }
            """)
        write(pkg / "src" / "twice.cone", """
            mod twice;

            pub fn of(n: i64) i64 {
              n + n
            }
            """)
        write(pkg / "src" / "fmt" / "fmt.cone", """
            mod fmt;

            import stdio;

            pub fn line(label: &str, n: i64) {
              stdio.printStr(label);
              stdio.print <- " = ";
              stdio.print <- n;
              stdio.print <- "\\n";
            }
            """)
        run = self.congo("run", cwd=pkg)
        # 19+23 = 42; 7/2 = 3.5, printed by %g; 3000000000 fits no i32, printed
        # unsigned; -5 through the C function directly; twice.of(21) = 42;
        # tripled(5) = 15, from the organisational file
        self.assertEqual(self.program_output(run),
                         "sum = 42\nhalf = 3.5\nbig = 3000000000\n-5\n"
                         "twice = 42\ntripled = 15\n")
        desc = (pkg / "build" / "debug" / "show.conebuild").read_text()
        # The organisational file joins the root; each child module has its
        # own import line where it imports
        self.assertIn("src/util/extra.cone", desc)
        self.assertRegex(desc, r"fmt: \{\n.*fmt\.cone\"\n\s+import stdio:")
        self.assertRegex(desc, r"twice: \{\n.*twice\.cone\"\n\s+\}")
        # Release: the same program, optimised
        run = self.congo("run", "--release", cwd=pkg)
        self.assertIn("twice = 42", self.program_output(run))
        self.assertTrue((pkg / "build" / "release" / f"show{congo.EXE_EXT}").is_file())
        self.assertIn("build: release",
                      (pkg / "build" / "release" / "show.conebuild").read_text())

    def test_layout_report(self):
        """'congo layout' builds with conec's --layout and prints each struct's
        size, alignment, field offsets and padding; a second run prints it again
        (nothing comes from the cache), and a plain build prints none."""
        self.congo("new", "lay", cwd=self.root)
        pkg = self.root / "lay"
        write(pkg / "src" / "lay.cone", """
            mod lay;

            struct Padded {
              a: u8;
              b: u64;
              c: u8;
            }

            fn main() i32 {
              let p = Padded(1, 2, 3);
              _ = p;
              0i32
            }
            """)
        plain = self.congo("build", cwd=pkg)
        self.assertNotIn("PADDED", plain.stdout)
        for _ in range(2):
            ran = self.congo("layout", cwd=pkg)
            self.assertIn("lay.Padded: size 24, align 8, padding 14 PADDED", ran.stdout)
            self.assertIn("+8 b, 8 bytes", ran.stdout)

    def test_release_symbols_and_strip(self):
        """A release build carries debug info, so a profiler can name its
        functions: on Windows its link writes a PDB beside the program, naming
        the program's functions; '--strip' leaves the info out of every compile
        and writes no PDB; a debug build writes one too. On Linux the
        info stays in the ELF, which '--strip' makes smaller."""
        self.congo("new", "sym", cwd=self.root)
        pkg = self.root / "sym"
        write(pkg / "src" / "sym.cone", """
            mod sym;

            import stdio use *;

            // Recursive, so optimisation leaves it a function of its own
            fn fibonacciNumber(n: i32) i32 {
              if n < 2i32 { n } else { fibonacciNumber(n - 1i32) + fibonacciNumber(n - 2i32) }
            }

            fn main() i32 {
              print <- fibonacciNumber(20i32);
              print <- "\\n";
              0i32
            }
            """)
        exe = pkg / "build" / "release" / f"sym{congo.EXE_EXT}"
        pdb = exe.with_suffix(".pdb")
        self.congo("build", "--release", cwd=pkg)
        self.assertTrue(exe.is_file())
        symbolled = exe.stat().st_size
        if IS_WINDOWS:
            self.assertTrue(pdb.is_file(), "a release link writes a PDB")
            self.assertTrue(b"fibonacciNumber" in pdb.read_bytes(),
                            "the PDB names the program's functions")
        # Stripped: the same exe path, no PDB left from the build before
        self.congo("build", "--release", "--strip", cwd=pkg)
        self.assertTrue(exe.is_file())
        self.assertFalse(pdb.exists(), "--strip writes no PDB, and removes the last one")
        if not IS_WINDOWS:
            self.assertLess(exe.stat().st_size, symbolled)
        # A debug build has its own folder, and writes a PDB unless stripped
        self.congo("build", cwd=pkg)
        if IS_WINDOWS:
            self.assertTrue((pkg / "build" / "debug" / "sym.pdb").is_file(), "a debug link writes a PDB")
        self.congo("build", "--strip", cwd=pkg)
        self.assertFalse((pkg / "build" / "debug" / "sym.pdb").exists(), "--strip writes no PDB in debug either")

    def lt_package(self) -> Path:
        """A program whose String crosses into collections and whose trait
        object is called through its vtable, with an example."""
        self.congo("new", "lt", cwd=self.root)
        pkg = self.root / "lt"
        write(pkg / "src" / "lt.cone", """
            mod lt;

            import stdio use *;
            import collections use *;

            trait Speak { pub fn word(self: &) &str; }
            struct Dog is Speak {
              pub n: i32;
              pub fn word(self: &) &str { "woof" }
            }

            fn speak(s: &<Speak) &str { s.word() }

            // Recursive, so optimisation leaves it a function of its own
            fn fibonacciNumber(n: i32) i32 {
              if n < 2i32 { n } else { fibonacciNumber(n - 1i32) + fibonacciNumber(n - 2i32) }
            }

            fn main() i32 {
              var s = String();
              s <- "lt ";
              s.appendUInt(u64.from(fibonacciNumber(20i32)));
              s <- " ";
              let d = Dog(1i32);
              s <- speak(&d);
              print <- s.view();
              print <- "\\n";
              0i32
            }
            """)
        write(pkg / "examples" / "shown.cone", """
            mod shown;

            import stdio use *;

            fn main() i32 {
              print <- "ran\\n";
              0i32
            }
            """)
        return pkg

    def built(self, pkg: Path, *args: str) -> tuple[set[str], bool, str]:
        """Run 'congo <args>' over an empty build folder: the mode folders it
        wrote, whether any of them holds bitcode, and what it printed."""
        shutil.rmtree(pkg / "build", ignore_errors=True)
        run = self.congo(*args, cwd=pkg)
        folders = {f.name for f in (pkg / "build").iterdir() if f.is_dir()}
        return folders, any((pkg / "build").rglob("*.bc")), run.stdout

    def test_lto_is_the_default_of_a_release_build_and_run(self):
        """Covers tools/congo (congo.py, or src/ under CONGO_EXE): 'build' and
        'run' with --release optimise across the packages (ThinLTO) unless told
        --no-lto, into build/release; 'test' and 'layout' do only when told
        --lto; a release build without it goes in build/release-nolto. The
        program runs as the ordinary build's does (a call only out of line or
        through a vtable must not be dropped by the link) and the PDB still
        names its functions. A debug build never has it."""
        pkg = self.lt_package()
        run = self.congo("run", "--release", cwd=pkg)
        self.assertEqual(self.program_output(run), "lt 6765 woof\n")
        folder = pkg / "build" / "release"
        self.assertTrue((folder / "lt.bc").is_file(), "an --lto compile writes bitcode")
        self.assertTrue((folder / "core.bc").is_file())
        self.assertFalse((folder / f"lt{congo.OBJ_EXT}").exists(), "and no object")
        if IS_WINDOWS:
            self.assertTrue(b"fibonacciNumber" in (folder / "lt.pdb").read_bytes(),
                            "the PDB names the program's functions")
        self.assertIn("Optimising", run.stdout)

        on, off = ({"release"}, True), ({"release-nolto"}, False)
        debug = ({"debug"}, False)
        for expected, args in ((on, ("build", "--release")),
                               (on, ("run", "--release")),
                               (on, ("build", "--release", "--lto")),
                               (off, ("build", "--release", "--no-lto")),
                               (off, ("run", "--release", "--no-lto")),
                               (off, ("test", "--release")),
                               (off, ("test", "--release", "--no-lto")),
                               (on, ("test", "--release", "--lto")),
                               (off, ("layout", "--release")),
                               (on, ("layout", "--release", "--lto")),
                               (debug, ("build",)),
                               (debug, ("build", "--no-lto"))):
            with self.subTest(" ".join(args)):
                folders, bitcode, out = self.built(pkg, *args)
                print(f"congo {' '.join(args)}: wrote build/{', build/'.join(sorted(folders))},"
                      f" bitcode {bitcode}", file=sys.stderr)
                self.assertEqual((folders, bitcode), expected)
                self.assertEqual("Optimising" in out, bitcode)

        # An example and a lone file are run as a package is; each builds under
        # the Congo home, in the same folder names
        lone = self.root / "lone" / "alone.cone"
        write(lone, """
            mod alone;

            import stdio use *;

            fn main() i32 {
              print <- "alone\\n";
              0i32
            }
            """)
        builds = self.root / "home" / "lone"
        for run_args, cwd in ((("--example", "shown"), pkg), (("alone.cone",), lone.parent)):
            for extra, folder, optimised in (((), "release", True), (("--no-lto",), "release-nolto", False)):
                with self.subTest(" ".join(("run", "--release", *extra, *run_args))):
                    shutil.rmtree(builds, ignore_errors=True)
                    run = self.congo("run", "--release", *extra, *run_args, cwd=cwd)
                    self.assertEqual({f.name for f in builds.glob("*/*/*") if f.is_dir()}, {folder})
                    self.assertEqual("Optimising" in run.stdout, optimised)

        for args, said in ((("build", "--lto"), "--lto optimises a release build"),
                           (("build", "--release", "--lto", "--no-lto"),
                            "--lto and --no-lto contradict each other")):
            with self.subTest(" ".join(args)):
                refused = self.congo(*args, cwd=pkg, ok=False)
                self.assertNotEqual(refused.returncode, 0)
                self.assertIn(said, refused.stderr)
                self.assertEqual(len(refused.stderr.strip().splitlines()), 1, refused.stderr)

    def test_cone_llvm_options_reaches_the_thin_lto_link(self):
        """Covers compiler/c/genllvm (genlLtoLink): the options the environment
        variable CONE_LLVM_OPTIONS names are read by 'conec --lto-link' as a
        compile reads them, shown by LLVM's '-version', which prints LLVM's
        version and ends the run. The bitcode is made without the variable, so
        only the link sees it. (An option LLVM does not know is ignored without
        a word: LLVM's C call discards the complaint.)"""
        pkg = self.lt_package()
        self.congo("build", "--release", "--lto", cwd=pkg)
        bitcode = sorted((pkg / "build").rglob("*.bc"))
        self.assertTrue(bitcode)
        out = self.root / "linked"
        out.mkdir()
        link = [str(congo.find_conec()), "--lto-link", "-o", str(out), *map(str, bitcode)]
        env = dict(self.env)
        env.pop("CONE_LLVM_OPTIONS", None)
        plain = subprocess.run(link, env=env, capture_output=True, text=True)
        self.assertEqual(plain.returncode, 0, plain.stdout + plain.stderr)
        self.assertNotIn("LLVM version", plain.stdout + plain.stderr)
        env["CONE_LLVM_OPTIONS"] = "-version"
        named = subprocess.run(link, env=env, capture_output=True, text=True)
        self.assertIn("LLVM version", named.stdout + named.stderr, "the link never read the variable")

    @unittest.skipUnless(sys.platform.startswith("linux") and (shutil.which("clang-23") or shutil.which("clang")), "--sanitize links with clang on Linux")
    def test_sanitize_address_instruments_conestd(self):
        """A heap use-after-free inside a conestd C function (cone_consoleWriteParts
        reads its parts array, here freed) is reported with the conestd frame under
        --sanitize=address; the same program built plain is not instrumented, and
        links the plain conestd."""
        write(self.root / "uaf.cone", """
            mod uaf;

            import libc;

            extern fn cone_consoleWriteParts(fd: i32, parts: *usize, count: usize);

            fn main() i32 {
              let parts = libc.malloc(16usize) as *usize;
              *parts = 0usize;
              libc.free(parts as *u8);
              cone_consoleWriteParts(1i32, parts, 1usize);
              0i32
            }
            """)
        plain = self.congo("run", "uaf.cone", cwd=self.root, ok=False)
        self.assertNotIn("AddressSanitizer", plain.stdout + plain.stderr)
        san = self.congo("run", "--sanitize=address", "uaf.cone", cwd=self.root, ok=False)
        report = san.stdout + san.stderr
        self.assertNotEqual(san.returncode, 0)
        self.assertIn("ERROR: AddressSanitizer: heap-use-after-free", report)
        self.assertIn("cone_consoleWriteParts", report)
        self.assertIn("console.c", report)
        # The instrumented conestd is a library of its own, beside the plain one
        self.assertTrue((congo.conestd_path(congo.find_conec()).parent
                         / "conestd-sanitize-address" / "libconestd.a").is_file())

    @unittest.skipUnless(sys.platform.startswith("linux") and (shutil.which("clang-23") or shutil.which("clang")), "--sanitize links with clang on Linux")
    def test_sanitize_address_checks_cone_code(self):
        """A heap use-after-free in the program's own Cone code is reported
        under --sanitize=address, naming the Cone function that reads, and is
        reported too from a --lto build, whose instrumented modules are linked
        by ThinLTO."""
        write(self.root / "uafcone.cone", """
            mod uafcone;

            import libc;
            import stdio use *;

            fn readFreed(p: *u64) u64 { *p }

            fn main() i32 {
              let p = libc.malloc(8usize) as *u64;
              *p = 5u64;
              libc.free(p as *u8);
              printUInt(readFreed(p));
              0i32
            }
            """)
        san = self.congo("run", "--sanitize=address", "uafcone.cone", cwd=self.root, ok=False)
        report = san.stdout + san.stderr
        self.assertNotEqual(san.returncode, 0, report)
        self.assertIn("ERROR: AddressSanitizer: heap-use-after-free", report)
        # The frame that read is the Cone function's
        self.assertRegex(report, r"#0 0x[0-9a-f]+ in \S*readFreed")
        # (inlined into 'main' there, so only the report is asked for)
        lto = self.congo("run", "--release", "--lto", "--sanitize=address", "uafcone.cone",
                         cwd=self.root, ok=False)
        self.assertIn("ERROR: AddressSanitizer: heap-use-after-free", lto.stdout + lto.stderr)

    @unittest.skipUnless(sys.platform.startswith("linux") and (shutil.which("clang-23") or shutil.which("clang")), "--sanitize links with clang on Linux")
    def test_sanitize_thread_finds_a_data_race(self):
        """Two threads that write one place with nothing between them are
        reported as a data race under --sanitize=thread, naming the Cone
        function."""
        write(self.root / "racecone.cone", """
            mod racecone;

            import libc;
            import thread;

            struct Tally is trust Sendable { pub count: *u64; }

            fn bump(t: Tally) {
              var i = 0u64;
              while i < 100000u64 {
                *t.count = *t.count + 1u64;
                i = i + 1u64;
              }
            }

            fn main() i32 {
              let count = libc.malloc(8usize) as *u64;
              *count = 0u64;
              let a = thread.start(Tally(count), &bump);
              let b = thread.start(Tally(count), &bump);
              a.join();
              b.join();
              libc.free(count as *u8);
              0i32
            }
            """)
        san = self.congo("run", "--sanitize=thread", "racecone.cone", cwd=self.root, ok=False)
        report = san.stdout + san.stderr
        self.assertNotEqual(san.returncode, 0, report)
        self.assertIn("WARNING: ThreadSanitizer: data race", report)
        self.assertRegex(report, r"#0 (0x[0-9a-f]+ in )?\S*bump")

    @unittest.skipUnless(sys.platform.startswith("linux") and (shutil.which("clang-23") or shutil.which("clang")), "--sanitize links with clang on Linux")
    def test_sanitize_passes_a_clean_program(self):
        """A program with no fault (two threads, a lock, a channel, the heap)
        links and exits 0 with no report under each of the three kinds."""
        write(self.root / "cleancone.cone", """
            mod cleancone;

            import libc;
            import stdio use *;
            import thread;
            import sync use Arc, Mutex, Channel, Sender, Receiver;

            struct Teller {
              pub total: Arc[Mutex, u64];
              pub tx: Sender[u64];
            }

            fn work(t: Teller) {
              let tx = &t.tx;
              var k = 1u64;
              while k <= 1000u64 {
                (&uni *t.total) += k;
                tx <- k;
                k = k + 1u64;
              }
            }

            fn main() i32 {
              var tx: Sender[u64];
              var rx: Receiver[u64];
              tx, rx = Channel[u64].make();
              let total = Arc[Mutex, u64](0u64);
              let a = thread.start(Teller(total, tx.clone()), &work);
              let b = thread.start(Teller(total, tx), &work);
              var got = 0u64;
              var open = true;
              while open {
                match rx.recv() {
                  case let Some(k) { got = got + k; }
                  case is None[u64] { open = false; }
                }
              }
              a.join();
              b.join();
              let count = libc.malloc(8usize) as *u64;
              *count = got;
              printUInt(*count);
              printStr(" ");
              printUInt(*(&*total));
              printStr("\\n");
              libc.free(count as *u8);
              0i32
            }
            """)
        for kind in ("address", "thread", "leak"):
            with self.subTest(kind):
                san = self.congo("run", f"--sanitize={kind}", "cleancone.cone", cwd=self.root, ok=False)
                report = san.stdout + san.stderr
                self.assertEqual(san.returncode, 0, report)
                self.assertIn("1001000 1001000", san.stdout)
                self.assertNotIn("Sanitizer", report)

    def test_a_lone_file(self):
        write(self.root / "lone.cone", """
            mod lone;

            import stdio use *;

            fn main() i32 {
              print <- "lone ";
              print <- 6i64 * 7i64;
              print <- "\\n";
              0i32
            }
            """)
        run = self.congo("run", "lone.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "lone 42\n")
        # Nothing is written beside the file: a lone file's build is in the
        # home, in a folder named for the file and the first ten hex digits of
        # the SHA-1 of its absolute path, lower-cased on Windows
        self.assertFalse((self.root / "build").exists())
        spelled = str((self.root / "lone.cone").resolve())
        digest = hashlib.sha1((spelled.lower() if IS_WINDOWS else spelled).encode()).hexdigest()
        self.assertTrue((self.root / "home" / "lone" / f"lone-{digest[:10]}"
                         / compiler_folder(self.env) / "debug"
                         / f"lone{congo.EXE_EXT}").is_file())
        self.congo("clean", "lone.cone", cwd=self.root)
        self.assertEqual(list((self.root / "home" / "lone").iterdir()), [])

    # TEMPORARY, a provisional mechanism whose final design is open
    def test_define_reaches_the_compile(self):
        write(self.root / "flags.cone", """
            mod flags;

            import stdio use *;

            fn main() i32 {
              #if #defined("FAST") {print <- "fast ";} #else {print <- "slow ";}
              #if #define("LEVEL") == 7 {print <- 7i32;} #else {print <- 0i32;}
              print <- "\\n";
              0i32
            }
            """)
        run = self.congo("run", "-D", "FAST", "-DLEVEL=7", "flags.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "fast 7\n")
        run = self.congo("run", "flags.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "slow 0\n")
        # conec refuses a bad one, and Congo says which compile failed
        failed = self.congo("run", "--define=LEVEL=high", "flags.cone", cwd=self.root, ok=False)
        self.assertNotEqual(failed.returncode, 0)
        self.assertIn("-D LEVEL takes an integer", failed.stdout + failed.stderr)

    def test_the_hash_seed_is_drawn_once_per_process(self):
        # core's Hasher.seeded() starts from the process's seed, 64 random bits
        # from the OS that conestd draws on first use (processSeed): the same
        # for every ask within a run, never 0, and different on another run, so
        # a table keyed by it visits its entries in another order each time
        write(self.root / "seed.cone", """
            mod seed;

            import stdio use *;

            fn main() i32 {
              print <- processSeed();
              print <- " ";
              print <- processSeed();
              print <- " ";
              if Hasher.seeded().finish() == Hasher.withSeed(processSeed()).finish() {print <- "same";}
              else {print <- "different";}
              print <- "\\n";
              0i32
            }
            """)
        seeds = []
        for _ in range(3):
            run = self.congo("run", "seed.cone", cwd=self.root)
            first, again, same = self.program_output(run).split()
            self.assertEqual(first, again)
            self.assertNotEqual(first, "0")
            self.assertEqual(same, "same")
            seeds.append(first)
        self.assertEqual(len(set(seeds)), 3, "three runs, three seeds")

    def test_a_lone_file_under_a_non_ascii_folder(self):
        # A path beyond ASCII, in the folder and the file's name, reaches conec
        # whole: the source is read, and the build description, the object and
        # the executable are written into a build folder named for the file,
        # which conec and the linker are given
        name = "café日本"
        write(self.root / name / f"{name}.cone", """
            mod lone;

            import stdio use *;

            fn main() i32 {
              print <- "lone ";
              print <- 6i64 * 7i64;
              print <- "\\n";
              0i32
            }
            """)
        run = self.congo("run", f"{name}/{name}.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "lone 42\n")
        spelled = str((self.root / name / f"{name}.cone").resolve())
        digest = hashlib.sha1((spelled.lower() if IS_WINDOWS else spelled).encode()).hexdigest()
        self.assertTrue((self.root / "home" / "lone" / f"{name}-{digest[:10]}"
                         / compiler_folder(self.env) / "debug"
                         / f"lone{congo.EXE_EXT}").is_file())

    def test_a_compile_error_names_a_non_ascii_path(self):
        # conec prints the path in UTF-8, and Congo reads it as UTF-8 and
        # writes it so: the message names the file as it is spelled
        name = "café日本"
        write(self.root / name / "bad.cone", """
            mod bad;

            fn main() i32 {
              nosuch();
              0i32
            }
            """)
        run = subprocess.run([*CONGO, "run", f"{name}/bad.cone"], cwd=self.root,
                             env=self.env, capture_output=True)
        out = run.stdout.decode("utf-8").replace("\r\n", "\n")
        err = run.stderr.decode("utf-8").replace("\r\n", "\n")
        self.assertEqual(run.returncode, 1, out + err)
        spelled = (self.root / name / "bad.cone").resolve().as_posix()
        self.assertIn("Error 1019: The name nosuch does not refer to a declared name\n", out)
        self.assertIn(f"^--- {spelled}:4:3\n", out)
        self.assertIn("congo: error: could not compile bad", err)

    def test_a_package_edited_after_the_scan_is_refused_not_miscompiled(self):
        # Row 1537: a build scans every package first and compiles them in turn.
        # Here greet gains 'import time' once its turn comes (as a merge into
        # the folder a long build reads did to env, which gained 'import path'
        # 17 minutes into pegasusserver's build). The description was written
        # from the scan, so without a check conec stops with "the build
        # description provides nothing for 'import time'"; Congo says instead
        # that the package changed since it read it
        packages = self.root / "mypackages"
        self.registry(packages)
        write(packages / "greeting" / "congo.toml",
              '[package]\nname = "greet"\nversion = "1.2.3"\noutput = "library"\n')
        source = packages / "greeting" / "src" / "greet.cone"
        write(source, """
            mod greet;

            import stdio;

            pub fn hello() {
              stdio.print <- "greet\\n";
            }
            """)
        write(self.root / "app.cone", """
            mod app;

            import greet;

            fn main() i32 {
              greet.hello();
              0i32
            }
            """)
        edit = textwrap.dedent(f"""
            import sys
            from pathlib import Path
            sys.path.insert(0, {str(HERE)!r})
            import congo
            real = congo.compile_unit
            def compile_unit(conec, unit, *rest, **named):
                if unit.pkg.name == "greet":
                    src = Path({str(source)!r})
                    src.write_text(src.read_text().replace("import stdio;", "import stdio;\\nimport time;"))
                return real(conec, unit, *rest, **named)
            congo.compile_unit = compile_unit
            sys.exit(congo.main(["run", "app.cone"]))
            """)
        run = subprocess.run([sys.executable, "-c", edit], cwd=self.root, env=self.env,
                             capture_output=True, text=True)
        said = run.stdout + run.stderr
        self.assertNotEqual(run.returncode, 0, said)
        self.assertIn("changed since Congo read it", said)
        self.assertNotIn("provides nothing", said)

    def test_a_package_from_the_registry_importing_stdio(self):
        packages = self.root / "mypackages"
        self.registry(packages)
        # The folder's name is not the package's: the manifest names it, and
        # names the include file greet's compile generates
        write(packages / "greeting" / "congo.toml",
              '[package]\nname = "greet"\nversion = "1.2.3"\noutput = "library"\n')
        write(packages / "greeting" / "src" / "greet.cone", """
            mod greet;

            import stdio;

            pub var @threadlocal count: i64 = 3i64;

            pub fn hello(n: i64) {
              stdio.print <- "greet ";
              stdio.print <- n;
              stdio.print <- "\\n";
              count = count + 1i64;
            }
            """)
        # An include file written by hand at the package's root, out of date: it
        # is not read, and Congo says so
        write(packages / "greeting" / "greet.cone", """
            mod greet;

            pub extern fn gone();
            """)
        write(self.root / "app.cone", """
            mod app;

            import greet;

            fn main() i32 {
              greet.hello(greet.count + 4i64);
              greet.hello(greet.count * 10i64);
              0i32
            }
            """)
        run = self.congo("run", "app.cone", cwd=self.root)
        # count starts at 3: hello(3+4) prints 7 and makes it 4; hello(4*10)
        # prints 40. Built in order: libc (core's import), core, stdio (greet's
        # import), greet, app
        self.assertEqual(self.program_output(run), "greet 7\ngreet 40\n")
        compiled = [line.split()[1] for line in run.stdout.splitlines()
                    if line.strip().startswith("Compiling")]
        self.assertEqual(compiled, ["libc", "core", "stdio", "greet", "app"])
        self.assertIn("greeting", run.stderr)
        self.assertIn("greet.cone is not used", run.stderr)
        out = lone_out(self, "app")
        self.assertIn("pub extern fn hello(n: i64);", (out / "greet.cone").read_text())

    def test_an_include_file_imports_another_package(self):
        # Three packages: b defines Counter and its method; a imports b and
        # takes and returns b's Counter; the program imports a alone. a's
        # generated include file copies a's import of b, since an include file
        # is a module file like any other, and the program's description lists
        # b among its package lines for it to find [Jon 25 Sep]
        packages = self.root / "chain"
        self.registry(packages)
        for name in ("a", "b"):
            write(packages / name / "congo.toml",
                  f'[package]\nname = "{name}"\nversion = "0.1.0"\noutput = "library"\n')
        write(packages / "b" / "src" / "b.cone", """
            mod b;

            pub struct Counter {
              pub count: i64;
              pub step: i64;

              pub fn next(self) i64 {
                count + step
              }
            }
            """)
        write(packages / "a" / "src" / "a.cone", """
            mod a;

            import b;

            pub fn start(n: i64) b.Counter {
              b.Counter(n, 5i64)
            }

            pub fn advance(c: b.Counter) b.Counter {
              b.Counter(c.next(), c.step)
            }
            """)
        write(self.root / "app.cone", """
            mod app;

            import stdio;
            import a;

            fn main() i32 {
              let c = a.start(30i64);
              stdio.print <- c.next();
              stdio.print <- "\\n";
              let d = a.advance(a.advance(c));
              stdio.print <- d.count;
              stdio.print <- "\\n";
              stdio.print <- d.step;
              stdio.print <- "\\n";
              0i32
            }
            """)
        run = self.congo("run", "app.cone", cwd=self.root)
        # start(30) is Counter(30, 5), whose next() is 30+5 = 35, from b's
        # object. Advanced twice: (35, 5), then (40, 5), built in a's object
        self.assertEqual(self.program_output(run), "35\n40\n5\n")
        compiled = [line.split()[1] for line in run.stdout.splitlines()
                    if line.strip().startswith("Compiling")]
        self.assertEqual(compiled, ["libc", "core", "stdio", "b", "a", "app"])
        out = lone_out(self, "app")
        desc = (out / "app.conebuild").read_text()
        # The package lines: the whole closure, b included though the program
        # does not import it, each after what it imports, the prelude first
        # after libc, which the prelude imports
        tops = [line.split(":")[0] for line in desc.splitlines()
                if line.startswith("import ")]
        self.assertEqual(tops, ["import libc", "import core", "import stdio", "import b", "import a"])
        self.assertRegex(desc, r'\nimport b: ".*/app-[0-9a-f]+/[0-9a-f]{8}/debug/b\.cone"\n')
        # The program's own module imports only what it writes
        module = desc[desc.index("app: {"):]
        self.assertIn("import a:", module)
        self.assertIn("import stdio:", module)
        self.assertNotIn("import b:", module)
        # a's description lists b both ways: its module imports b, and b's is
        # the one include file its compile loads
        a_desc = (out / "a.conebuild").read_text()
        self.assertRegex(a_desc, r'\nimport b: ".*/app-[0-9a-f]+/[0-9a-f]{8}/debug/b\.cone"\n')
        self.assertRegex(a_desc[a_desc.index("a: {"):], r'import b: ".*/debug/b\.cone"')
        # a's generated include file imports b, as a's source does
        self.assertIn("\nimport b;\n", (out / "a.cone").read_text())

    def test_a_generic_alias_is_used_from_another_package(self):
        # A package's 'pub alias Items[T] = List[T]' is a public name of the
        # package: the program names 'a.Items[i64]' (and 'a.Rows[i64]', an alias
        # of that alias with a bound), and each use is expanded where it is
        # written, through a's generated include file
        packages = self.root / "genalias"
        self.registry(packages)
        write(packages / "a" / "congo.toml",
              '[package]\nname = "a"\nversion = "0.1.0"\noutput = "library"\n')
        write(packages / "a" / "src" / "a.cone", """
            mod a;

            import collections use List;

            pub alias Items[T] = List[T];
            pub alias Rows[T: Copy] = Items[T];

            pub fn make(n: i64) Items[i64] {
              var xs = Items[i64]();
              xs <- n, n + 1, n + 2;
              xs
            }
            """)
        write(self.root / "app.cone", """
            mod app;

            import stdio;
            import a;

            fn total(xs: &a.Rows[i64]) i64 {
              var sum = 0i64;
              each x in xs {
                sum = sum + x;
              }
              sum
            }

            fn main() i32 {
              let xs: a.Items[i64] = a.make(10i64);
              var ys = a.Rows[i64]();
              ys <- 1i64, 2i64;
              stdio.print <- total(&xs);
              stdio.print <- "\\n";
              stdio.print <- total(&ys);
              stdio.print <- "\\n";
              0i32
            }
            """)
        run = self.congo("run", "app.cone", cwd=self.root)
        # make(10) is 10, 11, 12: 33; ys is 1, 2: 3
        self.assertEqual(self.program_output(run), "33\n3\n")

    def test_an_include_file_records_the_types_that_change_shape(self):
        # A struct wrapping a List is shape-changing though it declares nothing,
        # found from its methods; a gauge that lends a number it bumps is not.
        # The methods are cut out of the package's include file, so the include
        # file says which: 'ShapeChanging' is written into the type's 'is' list,
        # and an importer takes the type as the file says
        packages = self.root / "shapes"
        self.registry(packages)
        write(packages / "shapes" / "congo.toml",
              '[package]\nname = "shapes"\nversion = "0.1.0"\noutput = "library"\n')
        write(packages / "shapes" / "src" / "shapes.cone", """
            mod shapes;

            import collections use List;

            pub struct Pt { pub x: i64; pub y: i64; }

            // Wraps a List: found shape-changing, with no 'is' list to add to
            pub struct Bag {
              items: List[Pt];

              pub fn empty() Bag { Bag(List[Pt]()) }
              pub fn first(self: &) &Pt { &items[0usize] }
              pub fn add(self: &mut, p: Pt) { items.push(p); }
            }

            // The same through a type that has an 'is' list already
            pub struct Shelf is Sendable {
              items: List[Pt];

              pub fn empty() Shelf { Shelf(List[Pt]()) }
              pub fn first(self: &) &Pt { &items[0usize] }
              pub fn add(self: &mut, p: Pt) { items.push(p); }
            }

            // Lends a number it writes: not found
            pub struct Gauge {
              n: i64;

              pub fn start(n: i64) Gauge { Gauge(n) }
              pub fn peek(self: &) &i64 { &n }
              pub fn bump(self: &mut) { n = n + 1; }
            }
            """)
        write(self.root / "good.cone", """
            mod good;

            import stdio;
            import shapes;

            fn viaGauge(g: &mut shapes.Gauge) i64 {
              let e = g.peek();
              g.bump();
              *e
            }

            fn usedFirst(bag: &mut shapes.Bag, p: shapes.Pt) i64 {
              let x = bag.first().x;
              bag.add(p);
              x
            }

            fn main() i32 {
              var g = shapes.Gauge.start(41i64);
              stdio.print <- viaGauge(&mut g);
              stdio.print <- "\\n";
              var bag = shapes.Bag.empty();
              bag.add(shapes.Pt(7i64, 0i64));
              stdio.print <- usedFirst(&mut bag, shapes.Pt(8i64, 0i64));
              stdio.print <- "\\n";
              0i32
            }
            """)
        run = self.congo("run", "good.cone", cwd=self.root)
        # The gauge's borrow reads the number it bumped; the bag's first is read before the push
        self.assertEqual(self.program_output(run), "42\n7\n")
        out = lone_out(self, "good")
        included = (out / "shapes.cone").read_text()
        # Bag and Shelf push to a list they own: shape-changing, and (the push is no reshape of what a
        # caller lends, absent a trait lending from self) recorded as keeping the shape as well
        self.assertIn("pub struct Bag is ShapeChanging, ShapeKeeping {", included)
        self.assertIn("pub struct Shelf is Sendable, ShapeChanging, ShapeKeeping {", included)
        # Not shape-changing, and its methods reshape nothing a caller borrows: recorded as
        # keeping the shape alone
        self.assertIn("pub struct Gauge is ShapeKeeping {", included)
        self.assertNotIn("Gauge is ShapeChanging", included)
        self.assertNotIn("ShapeKeeping, ShapeChanging", included)
        self.assertNotIn("Pt is", included)
        for name, spelling in (("bag", "shapes.Bag"), ("shelf", "shapes.Shelf")):
            write(self.root / f"{name}.cone", f"""
                mod {name};

                import shapes;

                fn viaShape(w: &mut {spelling}, p: shapes.Pt) i64 {{
                  let e = w.first();
                  w.add(p);
                  e.x
                }}

                fn main() i32 {{ 0i32 }}
                """)
            run = self.congo("run", f"{name}.cone", cwd=self.root, ok=False)
            self.assertNotEqual(run.returncode, 0, name)
            self.assertIn("could change the shape of a", run.stdout + run.stderr, name)

    def test_an_indirect_package_runs_its_init_once(self):
        # A diamond: the program imports a and c, each of which imports b, and
        # b holds a submodule. The program never imports b, yet b and its
        # submodule are modules of its compile, through a's and c's include
        # files, so the program's initAll() runs their 'init's and finalAll()
        # their 'final's
        packages = self.root / "diamond"
        self.registry(packages)
        for name in ("a", "b", "c"):
            write(packages / name / "congo.toml",
                  f'[package]\nname = "{name}"\nversion = "0.1.0"\noutput = "library"\n')
        write(packages / "b" / "src" / "b.cone", """
            mod b;

            import stdio;

            pub let value: i64;

            fn @initpure init() {
              value = sub.base + 7i64;
              stdio.print <- "b init ";
              stdio.print <- value;
              stdio.print <- "\\n";
            }

            fn final() {
              stdio.print <- "b final\\n";
            }

            pub fn get() i64 {
              value
            }
            """)
        write(packages / "b" / "src" / "sub.cone", """
            pub mod sub;

            import stdio;

            pub let base: i64;

            fn @initpure init() {
              base = 100i64;
              stdio.print <- "b.sub init\\n";
            }

            fn final() {
              stdio.print <- "b.sub final\\n";
            }
            """)
        write(packages / "a" / "src" / "a.cone", """
            mod a;

            import stdio;
            import b;

            fn @initpure init() {
              stdio.print <- "a init ";
              stdio.print <- b.get();
              stdio.print <- "\\n";
            }

            fn final() {
              stdio.print <- "a final\\n";
            }

            pub fn readB() i64 {
              b.value
            }
            """)
        write(packages / "c" / "src" / "c.cone", """
            mod c;

            import stdio;
            import b;

            fn @initpure init() {
              stdio.print <- "c init\\n";
            }

            fn final() {
              stdio.print <- "c final\\n";
            }

            pub fn twiceB() i64 {
              b.get() * 2i64
            }
            """)
        write(self.root / "app.cone", """
            mod app;

            import stdio;
            import a;
            import c;

            fn main() i32 {
              initAll();
              stdio.print <- "main ";
              stdio.print <- a.readB();
              stdio.print <- " ";
              stdio.print <- c.twiceB();
              stdio.print <- "\\n";
              finalAll();
              0i32
            }
            """)
        run = self.congo("run", "app.cone", cwd=self.root)
        # b's submodule first, since b contains it: base is 100. Then b, once
        # though a and c both import it: value is 100+7 = 107, which a's init
        # reads back. Then c. main reads 107 through a and 2*107 = 214 through
        # c. Every final in exactly the reverse, each once
        self.assertEqual(self.program_output(run),
                         "b.sub init\nb init 107\na init 107\nc init\n"
                         "main 107 214\n"
                         "c final\na final\nb final\nb.sub final\n")
        compiled = [line.split()[1] for line in run.stdout.splitlines()
                    if line.strip().startswith("Compiling")]
        self.assertEqual(compiled, ["libc", "core", "stdio", "b", "a", "c", "app"])
        out = lone_out(self, "app")
        # b's generated include file declares b's 'init' and 'final' and its
        # submodule's, which is what the program's stitched pair calls
        generated = (out / "b.cone").read_text()
        self.assertEqual(generated.count("extern fn @initpure init();"), 2)
        self.assertEqual(generated.count("extern fn final();"), 2)
        self.assertIn("\nmod sub {", generated)
        # The program's own module imports a and c alone
        desc = (out / "app.conebuild").read_text()
        self.assertNotIn("import b:", desc[desc.index("app: {"):])

    def test_a_library_with_submodules(self):
        # A library laid out as a root, a folder submodule holding a one-file
        # submodule of its own, and a one-file submodule, its API re-exported at
        # the root. Its generated include file declares what the root reaches in
        # each submodule in a private nested block [Jon 25 Sep], and the program
        # reaches everything through the root
        packages = self.root / "libs"
        self.registry(packages)
        write(packages / "coll" / "congo.toml",
              '[package]\nname = "coll"\nversion = "0.1.0"\noutput = "library"\n')
        write(packages / "coll" / "src" / "coll.cone", """
            mod coll;

            pub use vec Stack;
            pub use kinds.Kind;

            pub fn classify(n: i64) kinds.Kind {
              if n < 10i64 {Small} else {Large}
            }

            pub fn code(k: kinds.Kind) i64 {
              if k is Small {1i64} else {2i64}
            }

            // Expanded in the program: it names vec's function and vec.cell's
            pub fn total(s: Stack) i64 inline {
              vec.sum(s) + vec.cell.bonus()
            }
            """)
        write(packages / "coll" / "src" / "vec" / "vec.cone", """
            pub mod vec;

            pub struct Stack {
              pub a: i64;
              pub b: i64;

              pub fn swap(self) Stack {
                Stack(b, a)
              }
            }

            pub fn sum(s: Stack) i64 {
              s.a + s.b
            }

            // Reached by nothing outside vec: not in the include file
            pub fn unseen() i64 {
              0i64
            }
            """)
        write(packages / "coll" / "src" / "vec" / "cell.cone", """
            pub mod cell;

            pub fn bonus() i64 {
              100i64
            }
            """)
        write(packages / "coll" / "src" / "kinds.cone", """
            pub mod kinds;

            pub enum Kind {
              Small, Large
            }
            """)
        write(self.root / "app.cone", """
            mod app;

            import stdio;
            import coll;

            fn main() i32 {
              let s = coll.Stack(3i64, 4i64).swap();
              stdio.print <- s.a;
              stdio.print <- "\\n";
              stdio.print <- coll.total(s);
              stdio.print <- "\\n";
              stdio.print <- coll.code(coll.classify(20i64));
              stdio.print <- "\\n";
              0i32
            }
            """)
        run = self.congo("run", "app.cone", cwd=self.root)
        # Stack(3, 4) swapped is (4, 3): a is 4; total is 4 + 3 from vec's
        # object, plus 100 from vec.cell's; 20 is Large, whose code is 2
        self.assertEqual(self.program_output(run), "4\n107\n2\n")
        out = lone_out(self, "app")
        generated = (out / "coll.cone").read_text()
        # The root's blocks are private, whatever their source said; a block
        # inside one keeps its 'pub', which opens it only to the package, so the
        # root reaches vec.cell as its source does
        for block in ("\nmod kinds {", "\nmod vec {", "\npub mod cell {"):
            self.assertIn(block, generated)
        self.assertNotIn("pub mod vec", generated)
        self.assertNotIn("pub mod kinds", generated)
        self.assertIn("pub extern fn sum(s: Stack) i64;", generated)
        self.assertIn("pub extern fn bonus() i64;", generated)
        self.assertNotIn("unseen", generated)
        # The program's description names coll's generated include file, and
        # coll's lists its module tree
        self.assertRegex((out / "app.conebuild").read_text(), r'import coll: ".*/debug/coll\.cone"')
        coll_desc = (out / "coll.conebuild").read_text()
        self.assertRegex(coll_desc, r"vec: \{\n.*vec\.cone\"\n\s+cell: \{")

    @unittest.skipUnless(IS_WINDOWS,"shlwapi is a Windows system library")
    def test_a_c_package_links_the_library_it_names(self):
        # A C package: its source is one '@c' module of declarations, its
        # include file is generated as any package's is, and its manifest names
        # the C library.
        # shlwapi is part of every Windows SDK and, unlike kernel32, is not
        # linked unless named, so the link fails until [link] names it
        packages = self.root / "cpkgs"
        self.registry(packages)
        write(packages / "winstr" / "congo.toml",
              '[package]\nname = "winstr"\nversion = "0.1.0"\noutput = "library"\n')
        write(packages / "winstr" / "src" / "winstr.cone", """
            // shlwapi's string functions, the part used here: '@c("Str")' binds
            // ToIntA to the C function StrToIntA
            mod @c("Str") winstr;

            pub extern {
              fn ToIntA(s: *u8) i32;
            }
            """)
        write(self.root / "app.cone", """
            mod app;

            import stdio;
            import winstr;

            fn main() i32 {
              stdio.print <- winstr.ToIntA(&"1234" as *u8);
              stdio.print <- "\\n";
              stdio.print <- winstr.ToIntA(&"-56" as *u8) + 100i32;
              stdio.print <- "\\n";
              0i32
            }
            """)
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertEqual(run.returncode, 1)
        self.assertIn("unresolved external symbol StrToIntA", run.stderr)

        write(packages / "winstr" / "congo.toml",
              '[package]\nname = "winstr"\nversion = "0.1.0"\noutput = "library"\n'
              '\n[link]\nlibraries = ["shlwapi"]\n')
        run = self.congo("run", "app.cone", cwd=self.root)
        # StrToIntA("1234") is 1234; StrToIntA("-56") is -56, and -56 + 100 = 44
        self.assertEqual(self.program_output(run), "1234\n44\n")
        out = lone_out(self, "app")
        # The program is compiled against the C package's generated include
        # file, which keeps its '@c' line, and the C package's object, which
        # defines nothing, is linked like any other
        self.assertRegex((out / "app.conebuild").read_text(),
                         r'import winstr: ".*/debug/winstr\.cone"')
        self.assertIn('mod @c("Str") winstr;', (out / "winstr.cone").read_text())
        self.assertTrue((out / f"winstr{congo.OBJ_EXT}").is_file())

        # So a C package may hold more than the one file: a helper of its own,
        # which its object defines and nothing outside it reaches
        write(packages / "winstr" / "src" / "more.cone", "fn helper() {}\n")
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "1234\n44\n")
        self.assertNotIn("helper", (out / "winstr.cone").read_text())

    def test_link_paths_find_a_c_library_in_the_package(self):
        # A C library built here, into a folder of the package that only [link]
        # paths names: 'triple' multiplies by three
        packages = self.root / "cpkgs"
        self.registry(packages)
        pkg = packages / "tri"
        write(pkg / "csrc" / "triple.c", "int triple(int n) { return 3 * n; }\n")
        (pkg / "clib").mkdir()
        if congo.IS_WINDOWS:
            env = congo.Linker.vs_environment()
            for tool, *args in (["cl", "/nologo", "/c", "/Fo:triple.obj", "triple.c"],
                                ["lib", "/nologo", "triple.obj", "/OUT:../clib/tri3.lib"]):
                found = shutil.which(tool, path=env["PATH"])
                subprocess.run([found, *args], cwd=pkg / "csrc", env=env, check=True,
                               capture_output=True)
        else:
            for command in (["cc", "-c", "-fPIC", "-o", "triple.o", "triple.c"],
                            ["ar", "rcs", "../clib/libtri3.a", "triple.o"]):
                subprocess.run(command, cwd=pkg / "csrc", check=True, capture_output=True)
        write(pkg / "congo.toml",
              '[package]\nname = "tri"\nversion = "0.1.0"\noutput = "library"\n'
              '\n[link]\nlibraries = ["tri3"]\npaths = ["clib"]\n')
        write(pkg / "src" / "tri.cone", "mod @c tri;\n\npub extern fn triple(n: i32) i32;\n")
        write(self.root / "app.cone", """
            mod app;

            import stdio;
            import tri;

            fn main() i32 {
              stdio.print <- tri.triple(14i32);
              stdio.print <- "\\n";
              0i32
            }
            """)
        run = self.congo("run", "app.cone", cwd=self.root)
        # 3 * 14 = 42
        self.assertEqual(self.program_output(run), "42\n")

    def tri_package(self, packages: Path, link: str) -> Path:
        """The C package 'tri' over tri3, a C library built here into its clib/
        folder ('triple' multiplies by three), with the [link] text link, and an
        app.cone calling triple(14)."""
        pkg = packages / "tri"
        write(pkg / "csrc" / "triple.c", "int triple(int n) { return 3 * n; }\n")
        (pkg / "clib").mkdir()
        if congo.IS_WINDOWS:
            env = congo.Linker.vs_environment()
            for tool, *args in (["cl", "/nologo", "/c", "/Fo:triple.obj", "triple.c"],
                                ["lib", "/nologo", "triple.obj", "/OUT:../clib/tri3.lib"]):
                found = shutil.which(tool, path=env["PATH"])
                subprocess.run([found, *args], cwd=pkg / "csrc", env=env, check=True,
                               capture_output=True)
        else:
            for command in (["cc", "-c", "-fPIC", "-o", "triple.o", "triple.c"],
                            ["ar", "rcs", "../clib/libtri3.a", "triple.o"]):
                subprocess.run(command, cwd=pkg / "csrc", check=True, capture_output=True)
        write(pkg / "congo.toml",
              '[package]\nname = "tri"\nversion = "0.1.0"\noutput = "library"\n' + link)
        write(pkg / "src" / "tri.cone", "mod @c tri;\n\npub extern fn triple(n: i32) i32;\n")
        write(self.root / "app.cone", """
            mod app;

            import stdio;
            import tri;

            fn main() i32 {
              stdio.print <- tri.triple(14i32);
              stdio.print <- "\\n";
              0i32
            }
            """)
        return pkg

    def test_a_link_section_adds_to_the_plain_link_on_its_system(self):
        # The plain [link] applies on every system, and this system's section
        # adds to it. A section for another system is ignored: naming a library
        # that is nowhere would fail the link, if it were used.
        packages = self.root / "cpkgs"
        self.registry(packages)
        here = congo.HOST_OS
        others = [s for s in ("windows", "linux", "macos") if s != here]
        elsewhere = "".join(f'\n[link.{s}]\nlibraries = ["nosuchlib_{s}"]\n' for s in others)
        # The library is in the section, the folder it is in is the plain table's
        pkg = self.tri_package(packages, f'\n[link]\npaths = ["clib"]\n\n[link.{here}]\n'
                               f'libraries = ["tri3"]\n{elsewhere}')
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "42\n")        # 3 * 14
        # The reverse: the library in the plain table, the folder in the section
        head = '[package]\nname = "tri"\nversion = "0.1.0"\noutput = "library"\n'
        write(pkg / "congo.toml", head + f'\n[link]\nlibraries = ["tri3"]\n\n[link.{here}]\n'
              f'paths = ["clib"]\n{elsewhere}')
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "42\n")
        # And no plain [link] at all
        write(pkg / "congo.toml", head + f'\n[link.{here}]\nlibraries = ["tri3"]\n'
              f'paths = ["clib"]\n{elsewhere}')
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "42\n")

    def test_a_systems_libraries_follow_the_plain_ones(self):
        # Lists are concatenated, the plain table's first: the note after a
        # failed link names the libraries in that order, though the section is
        # written first, and another system's section adds none
        packages = self.root / "cpkgs"
        self.registry(packages)
        here = congo.HOST_OS
        other = "linux" if here != "linux" else "windows"
        self.tri_package(packages, f'\n[link.{here}]\nlibraries = ["nosuchlib_b", "nosuchlib_c"]\n'
                         f'\n[link]\nlibraries = ["nosuchlib_a"]\n\n[link.{other}]\n'
                         'libraries = ["nosuchlib_x"]\n')
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertEqual(run.returncode, 1)
        self.assertIn("tri names nosuchlib_a, nosuchlib_b, nosuchlib_c", run.stderr)
        self.assertNotIn("nosuchlib_x", run.stderr)
        if congo.IS_WINDOWS:
            # The Windows SDK's libraries a package calls are named by that
            # package's [link.windows]; Congo's own link line has the C runtime's only
            line = next(l for l in run.stderr.splitlines() if "/SUBSYSTEM:CONSOLE" in l)
            self.assertIn("msvcrt.lib legacy_stdio_definitions.lib", line)
            for lib in ("synchronization", "shell32", "ws2_32", "ntdll"):
                self.assertNotIn(f"{lib}.lib", line)

    def test_link_sections_are_checked_on_every_system(self):
        # A section is read, whether or not it is this system's, so a mistake
        # in it is found on any machine; a library only reads its manifest
        self.congo("new", "lib1", "--lib", cwd=self.root)
        pkg = self.root / "lib1"
        head = '[package]\nname = "lib1"\nversion = "1.0.0"\noutput = "library"\n'

        def refused(link: str, want: str) -> None:
            write(pkg / "congo.toml", head + link)
            run = self.congo("build", cwd=pkg, ok=False)
            self.assertEqual(run.returncode, 1, link)
            self.assertIn(want, run.stderr, link)

        for system in ("windows", "linux", "macos"):
            refused(f'[link.{system}]\nlibraries = ["SDL2.lib"]\n',
                    f'[link.{system}] library "SDL2.lib" must be the library\'s bare name')
            refused(f'[link.{system}]\nlibs = ["SDL2"]\n',
                    f"'libs' is not a [link.{system}] key; the keys are libraries, paths"
                    " and runtime")
            refused(f'[link.{system}]\nruntime = "SDL2"\n',
                    f"[link.{system}] runtime must be a list of strings")
            refused(f'[link.{system}]\npaths = "clib"\n',
                    f"[link.{system}] paths must be a list of strings")
            refused(f'[link]\nlibraries = ["a"]\n[link.{system}]\nruntime = ["x.dll"]\n',
                    f'[link.{system}] runtime "x.dll" must be the DLL\'s bare name')
            refused(f'[link]\n{system} = ["x"]\n',
                    f"[link] {system} must be a table: write it as [link.{system}]")
        sections = ("[link.freebsd] is not a link section; the sections are [link.windows],"
                    " [link.linux] and [link.macos]")
        refused('[link.freebsd]\nlibraries = ["a"]\n', sections)
        refused('[link]\nlibraries = ["a"]\n[link.freebsd]\nlibraries = ["a"]\n', sections)
        refused('[link.windows]\nlibraries = ["a"]\n[link.windows.x]\nlibraries = ["a"]\n',
                "[link.windows.x] is not a link section; the sections are")
        # The plain table's own errors are as they were
        refused('[link]\nlibraries = ["SDL2.lib"]\n[link.linux]\nlibraries = ["a"]\n',
                '[link] library "SDL2.lib" must be the library\'s bare name')
        refused('[link]\nlibs = ["SDL2"]\n', "'libs' is not a [link] key")
        # All three at once, with the same keys as [link], is fine (a library
        # links nothing, so the names are only read)
        write(pkg / "congo.toml", head + '\n[link]\nlibraries = ["z"]\n'
              '\n[link.windows]\nlibraries = ["user32"]\npaths = ["w"]\nruntime = ["w3"]\n'
              '\n[link.linux]\nlibraries = ["ssl", "crypto"]\npaths = ["l"]\n'
              '\n[link.macos]\nlibraries = ["objc"]\n')
        self.congo("build", cwd=pkg)

    def test_a_dotted_table_is_part_of_the_table_it_starts_with(self):
        # [link.linux] does not make an unknown table of the manifest a known
        # one, and [package.x] is a [package] key that is not one
        self.congo("new", "lib1", "--lib", cwd=self.root)
        pkg = self.root / "lib1"
        head = '[package]\nname = "lib1"\nversion = "1.0.0"\noutput = "library"\n'
        write(pkg / "congo.toml", head + '[link.linux]\nlibraries = ["a"]\n[extra.linux]\n')
        run = self.congo("build", cwd=pkg, ok=False)
        self.assertIn("[extra] is not part of a Congo manifest, which holds [package],"
                      " [link], [native] and [build].", run.stderr)
        write(pkg / "congo.toml", head + '[package.x]\nk = 1\n')
        run = self.congo("build", cwd=pkg, ok=False)
        self.assertIn("'x' is not a [package] key; the keys are name, version, output,"
                      " targets, quiet, os and reaches", run.stderr)

    def test_the_prelude_rests_on_libc(self):
        # core imports libc, a C package the compiler gives no prelude, so libc
        # is compiled first, with no package line for core, whose include file
        # does not exist yet; every later description names libc before core
        self.congo("new", "hello", cwd=self.root)
        pkg = self.root / "hello"
        run = self.congo("run", cwd=pkg)
        self.assertEqual(self.program_output(run), "Hello, world!\n")
        compiled = [line.split()[1] for line in run.stdout.splitlines()
                    if line.strip().startswith("Compiling")]
        self.assertEqual(compiled, ["libc", "core", "stdio", "hello"])
        out = pkg / "build" / "debug"
        self.assertNotRegex((out / "libc.conebuild").read_text(), r"(?m)^import ")
        self.assertIn("import libc pub use malloc;", (out / "core.cone").read_text())
        self.assertIn('mod @c libc;', (out / "libc.cone").read_text())
        core_desc = (out / "core.conebuild").read_text()
        self.assertRegex(core_desc, r'\nimport libc: ".*/hello/build/debug/libc\.cone"\n')
        self.assertNotIn("import core", core_desc)
        hello_desc = (out / "hello.conebuild").read_text()
        self.assertRegex(hello_desc, r'\nimport libc: ".*/libc\.cone"\nimport core: ".*/core\.cone"\n')

        # libc built on its own needs no core at all: it is the whole build.
        # Asked of the build order, so nothing is written into the repository
        registry = congo.Registry([congo.REPO_PACKAGES])
        libc = registry.find("libc")
        self.assertEqual([u.pkg.name for u in congo.build_order(libc, registry)], ["libc"])
        core = registry.find("core")
        self.assertEqual([u.pkg.name for u in congo.build_order(core, registry)],
                         ["libc", "core"])

    def test_sculpt_links_with_no_sdl3(self):
        # A program importing sculpt, which meshes on the CPU through sdfmesh,
        # reaches no GPU package, so it links on a machine with no SDL3 (a
        # server). The packages compiled show it wherever this runs; on a
        # machine without SDL3 the link would fail as well
        pkg = self.root / "headless"
        write(pkg / "congo.toml",
              '[package]\nname = "headless"\nversion = "0.1.0"\noutput = "executable"\n')
        write(pkg / "src" / "headless.cone",
              'mod headless;\n\nimport stdio use *;\nimport sculpt;\n\n'
              'fn main() i32 {\n  print <- "linked\\n";\n  0i32\n}\n')
        run = self.congo("run", cwd=pkg)
        compiled = [line.split()[1] for line in run.stdout.splitlines()
                    if line.strip().startswith("Compiling")]
        self.assertIn("sdfmesh", compiled)
        for name in ("sdl", "vulkan", "window", "gpu", "gpuwork"):
            self.assertNotIn(name, compiled)
        self.assertEqual(self.program_output(run), "linked\n")

    def test_the_os_layer_sample(self):
        # samples/oslayer, copied here and run: libc and posix from the
        # repository's packages, posix importing libc. Each step prints 'ok' when
        # what it checked held; the program exits with the count that did not.
        # The same program and the same output on Windows and on Linux
        sample = self.root / "oslayer"
        shutil.copytree(congo.REPO / "samples" / "oslayer", sample,
                        ignore=shutil.ignore_patterns("build"))
        # The program works in a fixed-name folder, 'oslayer-tour', under TEMP;
        # its own TEMP keeps two runs at once (row 1489) out of each other's way
        own_temp = self.root / "temp"
        own_temp.mkdir()
        for name in ("TEMP", "TMP", "TMPDIR"):
            self.env[name] = str(own_temp)
        run = self.congo("run", cwd=sample)
        compiled = [line.split()[1] for line in run.stdout.splitlines()
                    if line.strip().startswith("Compiling")]
        self.assertEqual(compiled, ["libc", "core", "stdio", "posix", "oslayer"])
        self.assertEqual(self.program_output(run), textwrap.dedent("""\
            memory
              ok    100 squares kept through 6 reallocs sum to 328350
              ok    calloc gives zeroed memory
            files
              ok    wrote 23 bytes to notes.txt
              ok    read the same 23 bytes back
              ok    stat: notes.txt exists, a regular file of 23 bytes
              ok    stat: missing.txt does not exist
            directories
              ok    mkdir made sub
              ok    chdir went into sub
              ok    getcwd there is getcwd here with a separator and sub after it
              ok    chdir came back out
              ok    realpath of sub/../notes.txt is here with a separator and notes.txt after it
              ok    listing found two entries: notes.txt (a file) and sub (a directory)
            processes and the environment
              ok    setenv set OSLAYER_GREETING
              ok    getenv reads it back
              ok    popen captured what the child printed, the variable included
                    the child said: hello from a child
              ok    system returns the command's exit status
            cleaning up
              ok    removed notes.txt
              ok    removed sub
              ok    left and removed oslayer-tour
            """))
        # posix's include file imports libc, answered by the program's package
        # line for libc; the program imports both
        out = sample / "build" / "debug"
        self.assertIn("import libc;", (out / "posix.cone").read_text())
        self.assertRegex((out / "posix.conebuild").read_text(),
                         r'\nimport libc: ".*/libc\.cone"\nimport core: ".*/core\.cone"\n')

    def test_every_sample_compiles(self):
        # Every program under samples/ is compiled for its own target, so none
        # can rot unseen (webgl did, from #393 until 016a0e83). A sample with a
        # congo.toml is a package: copied here and built by Congo. Any other is
        # a lone program, its designated file named for its folder, compiled by
        # conec alone; one holding wasm.syms (the browser's imports) is for
        # WebAssembly. A folder with no .cone file at all (a retired sample's
        # leftover build folder) is passed over
        samples = congo.REPO / "samples"
        seen = []
        for folder in sorted(p for p in samples.iterdir() if p.is_dir()):
            if not any(folder.rglob("*.cone")):
                continue
            seen.append(folder.name)
            with self.subTest(sample=folder.name):
                if (folder / "congo.toml").is_file():
                    copy = self.root / "samples" / folder.name
                    shutil.copytree(folder, copy, ignore=shutil.ignore_patterns("build"))
                    self.congo("build", cwd=copy)
                    continue
                main = folder / f"{folder.name}.cone"
                self.assertTrue(main.is_file(), f"{folder.name} has no {main.name}")
                target = ["--wasm"] if (folder / "wasm.syms").is_file() else []
                out = self.root / "samples-out" / folder.name
                out.mkdir(parents=True)
                run = subprocess.run([str(congo.REPO_CONEC), *target, "-o", str(out), main.name],
                                     cwd=folder, capture_output=True, text=True)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                self.assertNotRegex(run.stdout + run.stderr, r"(?m)^Error \d+",
                                    f"{folder.name}:\n{run.stdout}{run.stderr}")
        self.assertIn("oslayer", seen)
        self.assertIn("webgl", seen)

    def test_conec_reports_a_sane_compile_time(self):
        # conec's closing line gives the time the compile took. On Linux the
        # timer once read only the nanoseconds within the current second, so a
        # stage that crossed a second boundary wrapped the unsigned total to
        # 2^64 ns ("1.84467e+10 sec"). Only a boundary falling inside a timed
        # stage wrapped (3 compiles of this program in 60 on the VM), so the
        # compiles go on for three seconds, each a small positive time: the old
        # timer failed this most runs, the fixed one never does
        src = self.root / "timed.cone"
        write(src, "mod timed;\nfn main() {}\n")
        out = self.root / "timed-out"
        out.mkdir()
        until = time.monotonic() + 3.0
        while time.monotonic() < until:
            run = subprocess.run([str(congo.REPO_CONEC), "-o", str(out), src.name],
                                 cwd=self.root, capture_output=True, text=True)
            said = re.search(r"Compile finished in (\S+) sec", run.stdout + run.stderr)
            self.assertIsNotNone(said, run.stdout + run.stderr)
            secs = float(said.group(1))
            self.assertTrue(0.0 <= secs < 60.0, f"conec says the compile took {secs} sec")

    @unittest.skipUnless(IS_WINDOWS, "libc binds the Windows C runtime")
    def test_the_geomath_example(self):
        # packages/geomath/examples/tour.cone, run where it stands as a lone
        # file: geomath from the registry, compiled alone as a library over
        # libc (it needs no collections), and the example linked against its
        # object. Its build is in the home, so nothing is written into the
        # repository
        example = congo.REPO_PACKAGES / "geomath" / "examples" / "tour.cone"
        run = self.congo("run", str(example), cwd=self.root)
        compiled = [line.split()[1] for line in run.stdout.splitlines()
                    if line.strip().startswith("Compiling")]
        self.assertEqual(compiled, ["libc", "core", "stdio", "geomath", "tour"])
        self.assertEqual(self.program_output(run), textwrap.dedent("""\
            perspective, 60 degrees, 16:9:
                 0.9743   0.0000   0.0000   0.0000
                 0.0000   1.7321   0.0000   0.0000
                 0.0000   0.0000  -1.0010  -0.1001
                 0.0000   0.0000  -1.0000   0.0000
            view from (0, 2, 5) looking at the origin:
                 1.0000   0.0000   0.0000   0.0000
                 0.0000   0.9285  -0.3714   0.0000
                 0.0000   0.3714   0.9285  -5.3852
                 0.0000   0.0000   0.0000   1.0000
            the origin, seen by the camera: (0.0000, 0.0000, -5.3852)
            its distance from the eye: 5.3852
            a unit box at the origin is inside
            a ball behind the camera is outside

            a quarter turn about z: (0.0000, 0.0000, 0.7071, 0.7071)
            x turned by it: (0.0000, 1.0000, 0.0000)
            halfway there, by slerp: (0.0000, 0.0000, 0.3827, 0.9239)
            an eighth turn, made directly: (0.0000, 0.0000, 0.3827, 0.9239)
            x turned by the halfway orientation: (0.7071, 0.7071, 0.0000)

            placed at (1, 2, 3), turned, scaled by 2:
                 0.0000  -2.0000   0.0000   1.0000
                 2.0000   0.0000   0.0000   2.0000
                 0.0000   0.0000   2.0000   3.0000
                 0.0000   0.0000   0.0000   1.0000
            its corner (1, 1, 1), placed: (-1.0000, 4.0000, 5.0000)
            and brought back by the inverse: (1.0000, 1.0000, 1.0000)

            the ray from the eye meets the box after 4.3081, at (0.0000, 0.4000, 1.0000)
            the arch's middle: (1.0000, 1.5000)
            which way it runs there: (3.0000, 0.0000)

            orange: 1.0000 0.5000 0.0000 alpha 1.0000
            screen: 1280 by 720
            """))
        # geomath's include file imports libc, and the example's description
        # finds geomath at its own compile's output
        out = lone_out(self, "tour")
        self.assertIn("import libc;", (out / "geomath.cone").read_text())
        self.assertRegex((out / "tour.conebuild").read_text(),
                         r'\nimport geomath: ".*/geomath\.cone"\n')
        self.assertFalse((example.parent / "build").exists())

    def test_an_import_loop_between_packages_is_refused(self):
        packages = self.root / "loop"
        self.registry(packages)
        for name, other in (("ping", "pong"), ("pong", "ping")):
            write(packages / name / "congo.toml",
                  f'[package]\nname = "{name}"\nversion = "0.1.0"\noutput = "library"\n')
            write(packages / name / "src" / f"{name}.cone",
                  f"mod {name};\n\nimport {other};\n\npub fn f() {{}}\n")
        write(self.root / "p.cone", "import ping;\n\nfn main() i32 {\n  0i32\n}\n")
        run = self.congo("run", "p.cone", cwd=self.root, ok=False)
        self.assertEqual(run.returncode, 1)
        self.assertIn("import loop between packages: ping -> pong -> ping", run.stderr)

    def test_a_program_named_like_a_package_it_reaches_builds_and_runs(self):
        # Bug 24 (#844, #848). A program's module is named by its own 'mod'
        # line, and a package it reaches through another may share the name:
        # the program is not a package, so the two are different things and
        # the build order must not read the one as a loop through the other.
        packages = self.root / "named"
        self.registry(packages)
        write(packages / "inner" / "congo.toml",
              '[package]\nname = "inner"\nversion = "0.1.0"\noutput = "library"\n')
        write(packages / "inner" / "src" / "inner.cone",
              "mod inner;\n\npub fn seven() i64 {\n  7i64\n}\n")
        write(packages / "outer" / "congo.toml",
              '[package]\nname = "outer"\nversion = "0.1.0"\noutput = "library"\n')
        write(packages / "outer" / "src" / "outer.cone",
              "mod outer;\n\nimport inner;\n\npub fn eight() i64 {\n  inner.seven() + 1i64\n}\n")
        write(self.root / "inner.cone",
              "mod inner;\n\nimport stdio use *;\nimport outer;\n\n"
              "fn main() i32 {\n  print <- outer.eight(), \"\\n\";\n  0i32\n}\n")
        run = self.congo("run", "inner.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "8\n")

    def test_an_import_loop_between_modules_is_refused(self):
        # Two sisters importing each other, and, once that is fixed, a child
        # importing a name of its parent: both loops, found before conec runs
        self.congo("new", "tree", cwd=self.root)
        pkg = self.root / "tree"
        write(pkg / "src" / "tree.cone", """
            mod tree;

            pub fn shared() i64 {
              1i64
            }

            fn main() i32 {
              0i32
            }
            """)
        write(pkg / "src" / "lexer.cone", "mod lexer;\n\nimport parser;\n")
        write(pkg / "src" / "parser" / "parser.cone", "mod parser;\n\nimport lexer;\n")
        run = self.congo("build", cwd=pkg, ok=False)
        self.assertEqual(run.returncode, 1)
        self.assertIn("import loop between modules of package tree:"
                      " tree.lexer -> tree.parser -> tree.lexer", run.stderr)
        self.assertIn("tree.parser imports tree.lexer at", run.stderr)
        self.assertFalse((pkg / "build" / "debug" / "tree.conebuild").exists())

        write(pkg / "src" / "parser" / "parser.cone", "mod parser extends lexer;\n")
        run = self.congo("build", cwd=pkg, ok=False)
        self.assertIn("tree.parser extends tree.lexer at", run.stderr)

        write(pkg / "src" / "parser" / "parser.cone", "mod parser;\n\nimport shared;\n")
        run = self.congo("build", cwd=pkg, ok=False)
        # lexer still imports parser, so the walk reaches parser through it
        self.assertIn("import loop between modules of package tree:"
                      " tree -> tree.lexer -> tree.parser -> tree", run.stderr)
        self.assertIn("tree contains tree.lexer; tree.lexer imports tree.parser at",
                      run.stderr)
        self.assertIn("tree.parser imports shared of tree at", run.stderr)
        self.assertIn("move what they share into a sister both import", run.stderr)

        # A sister both import, and the loop is gone
        write(pkg / "src" / "parser" / "parser.cone", "mod parser;\n")
        self.congo("build", cwd=pkg)

    def test_an_unknown_import_is_named(self):
        write(self.root / "p.cone", "import nosuch;\n\nfn main() i32 {\n  0i32\n}\n")
        run = self.congo("run", "p.cone", cwd=self.root, ok=False)
        self.assertIn("p.cone:1: import nosuch: no package named 'nosuch'", run.stderr)

    def test_a_manifest_is_checked(self):
        self.congo("new", "lib1", "--lib", cwd=self.root)
        pkg = self.root / "lib1"
        # No include file is written by hand: the build generates it
        self.assertFalse((pkg / "lib1.cone").exists())
        self.congo("build", cwd=pkg)
        self.assertTrue((pkg / "build" / "debug" / f"lib1{congo.OBJ_EXT}").is_file())
        self.assertIn("pub extern fn answer() i64;",
                      (pkg / "build" / "debug" / "lib1.cone").read_text())
        run = self.congo("run", cwd=pkg, ok=False)
        self.assertIn("is a library", run.stderr)
        write(pkg / "congo.toml", '[package]\nname = "lib1"\nversion = "1.0"\n'
                                  'output = "library"\n')
        self.assertIn("MAJOR.MINOR.PATCH", self.congo("build", cwd=pkg, ok=False).stderr)
        write(pkg / "congo.toml", '[package]\nname = "lib1"\nversion = "1.0.0"\n'
                                  'output = "library"\n[dependencies]\nstdio = "1"\n')
        self.assertIn("no dependencies section",
                      self.congo("build", cwd=pkg, ok=False).stderr)
        # [link] names a library by its bare name, and has two keys
        head = '[package]\nname = "lib1"\nversion = "1.0.0"\noutput = "library"\n'
        write(pkg / "congo.toml", head + '[link]\nlibraries = ["SDL2.lib"]\n')
        self.assertIn("bare name", self.congo("build", cwd=pkg, ok=False).stderr)
        write(pkg / "congo.toml", head + '[link]\nlibs = ["SDL2"]\n')
        self.assertIn("'libs' is not a [link] key",
                      self.congo("build", cwd=pkg, ok=False).stderr)
        write(pkg / "congo.toml", head + '[link]\nlibraries = ["SDL2"]\npaths = ["x"]\n')
        self.congo("build", cwd=pkg)     # a library links nothing, so names are only read

    def test_a_keyword_cannot_name_a_lone_file(self):
        # Wherever Congo takes a module's name from a file or a folder, a word
        # the compiler never reads as a name is refused, naming the file, before
        # a build description is written that the compiler could not read
        main = "fn main() i32 {\n  0i32\n}\n"
        write(self.root / "use.cone", main)
        run = self.congo("run", "use.cone", cwd=self.root, ok=False)
        self.assertIn("use.cone: with no 'mod' line it is named by its file: 'use' is a"
                      " Cone keyword", run.stderr)
        self.assertIn("give the file a 'mod' line", run.stderr)
        # The language refuses the word on a 'mod' line too, and so does Congo
        write(self.root / "use.cone", "mod use;\n\n" + main)
        run = self.congo("run", "use.cone", cwd=self.root, ok=False)
        self.assertIn("use.cone: 'mod use': 'use' is a Cone keyword", run.stderr)
        self.assertNotIn("Error 1129", run.stdout + run.stderr)
        # Named on its 'mod' line, the file's own name does not matter
        write(self.root / "use.cone", "mod usecheck;\n\n" + main)
        self.congo("run", "use.cone", cwd=self.root)

    def test_a_keyword_cannot_name_a_module(self):
        # The same, where a package's file or folder names a module
        self.congo("new", "shelf", "--lib", cwd=self.root)
        pkg = self.root / "shelf"
        write(pkg / "src" / "mut.cone", "mod mut;\n")
        run = self.congo("build", cwd=pkg, ok=False)
        self.assertIn("mut.cone: a one-file module is named by its file: 'mut' is a Cone"
                      " permission", run.stderr)
        (pkg / "src" / "mut.cone").unlink()
        write(pkg / "src" / "catch" / "catch.cone", "mod catch;\n")
        run = self.congo("build", cwd=pkg, ok=False)
        self.assertIn("catch.cone: a module folder names its module: 'catch' is reserved",
                      run.stderr)
        self.assertFalse((pkg / "build" / "debug" / "shelf.conebuild").exists())
        shutil.rmtree(pkg / "src" / "catch")
        write(pkg / "congo.toml", '[package]\nname = "match"\nversion = "0.1.0"\n'
                                  'output = "library"\n')
        run = self.congo("build", cwd=pkg, ok=False)
        self.assertIn("[package] name 'match' is a Cone keyword", run.stderr)
        run = self.congo("new", "if", cwd=self.root, ok=False)
        self.assertIn("'if' is a Cone keyword", run.stderr)
        self.assertFalse((self.root / "if").exists())


class Testing(unittest.TestCase):
    """congo test: a package's tests/ programs built against its generated
    include file, run, and compared; its examples/ programs built."""

    setUp = Scenarios.setUp
    tearDown = Scenarios.tearDown
    congo = Scenarios.congo

    @unittest.skipUnless(sys.platform == "win32", "link.exe writes the .ilk files")
    def test_a_test_build_leaves_no_ilk(self):
        pkg = self.counter(self.root)
        self.env.pop("LINK", None)
        build = pkg / "build"
        # _LINK_ comes after Congo's options on the link line, so it wins
        self.env["_LINK_"] = "/INCREMENTAL"
        self.congo("test", "doubles", "--no-run", cwd=pkg)
        self.assertTrue(list(build.rglob("*.ilk")), "_LINK_=/INCREMENTAL wins")
        del self.env["_LINK_"]
        # and the next link removes the .ilk that one left
        self.congo("test", "doubles", "--no-run", cwd=pkg)
        self.assertTrue(list(build.rglob("doubles.exe")))
        self.assertEqual(list(build.rglob("*.ilk")), [])

    def benched(self, root: Path) -> Path:
        """A library with two trivial benches, in programs of its bench folder."""
        pkg = root / "spun"
        write(pkg / "congo.toml",
              '[package]\nname = "spun"\nversion = "0.1.0"\noutput = "library"\n')
        write(pkg / "src" / "spun.cone", """
            mod spun;

            pub fn twice(n: u64) u64 {
              n * 2u64
            }
            """)
        prog = """
            mod {name};

            import spun;
            import testing use *;

            fn main() i32 {{
              var cfg = BenchConfig.standard();
              cfg.warmupMs = 1u32;
              cfg.rounds = 3u32;
              benchWith("{name} twice", &cfg, fn() {{ mem.blackBox(spun.twice(mem.blackBox(21u64))); }});
              0i32
            }}
            """
        write(pkg / "bench" / "first.cone", prog.format(name="first"))
        write(pkg / "bench" / "second.cone", prog.format(name="second"))
        return pkg

    def test_bench_writes_a_file_and_compares(self):
        pkg = self.benched(self.root)
        run = self.congo("bench", "--tag", "one", cwd=pkg)
        self.assertIn("first twice:", run.stdout)
        self.assertIn("second twice:", run.stdout)
        saved = pkg / "bench" / "results" / "one.txt"
        self.assertTrue(saved.is_file(), run.stdout)
        rows = [line.split("\t") for line in saved.read_text(encoding="utf-8").splitlines()]
        self.assertEqual(sorted(r[0] for r in rows), ["first twice", "second twice"])
        for r in rows:
            self.assertEqual(len(r), 4)
            # the shape of the line, not how long anything took
            self.assertRegex(r[1], r"^\d+\.\d{3}$")
            self.assertRegex(r[2], r"^\d+\.\d{3}$")
            self.assertEqual(r[3], "3")
        # Each printed ratio is the second run's saved median over the first's, to the digits
        # printed. The files hold the medians (to 3 places), so no timing enters into this.
        def medians(path):
            return {r[0]: float(r[1]) for r in (l.split("\t") for l in path.read_text(encoding="utf-8").splitlines())}

        def near(printed, new, old):
            # the files round to 0.001 (the +-0.0005) and the ratio prints to 0.01 (the +-0.005,
            # with a hair for float error)
            lo, hi = (new - 0.0005) / old, (new + 0.0005) / old
            return lo - 0.005001 <= float(printed) <= hi + 0.005001

        again = self.congo("bench", "--tag", "two", "--compare", str(saved), cwd=pkg)
        table = [l.split() for l in again.stdout.splitlines() if l.startswith(("first twice", "second twice"))
                 and l.split()[-1].replace(".", "").isdigit() and len(l.split()) >= 5]
        self.assertEqual(len(table), 2, again.stdout)
        first, second = medians(saved), medians(pkg / "bench" / "results" / "two.txt")
        for t in table:
            name = " ".join(t[:2])
            self.assertTrue(near(t[-1], second[name], first[name]), (t, first[name], second[name]))
        # Against a hand-edited file the ratio is the new median over the edited one
        edited = pkg / "bench" / "results" / "edited.txt"
        write(edited, "first twice\t1000000.000\t1.000\t3\nsecond twice\t1000000.000\t1.000\t3\n"
                      "gone away\t5.000\t1.000\t3\n")
        third = self.congo("bench", "--tag", "three", "--compare", str(edited), cwd=pkg)
        line = next(l for l in third.stdout.splitlines() if l.startswith("first twice") and "1000000.000" in l)
        new3 = medians(pkg / "bench" / "results" / "three.txt")["first twice"]
        self.assertTrue(near(line.split()[-1], new3, 1000000.0), (line, new3))
        self.assertTrue(any(l.startswith("gone away") and l.endswith("gone")
                            for l in third.stdout.splitlines()), third.stdout)

    def test_bench_time_limit_is_a_timeout_file(self):
        pkg = self.benched(self.root)
        (pkg / "bench" / "second.cone").unlink()
        slow = (pkg / "bench" / "first.cone").read_text(encoding="utf-8")
        write(pkg / "bench" / "first.cone", slow.replace("cfg.rounds = 3u32", "cfg.rounds = 1000000u32"))
        write(pkg / "bench" / "first.timeout", "1\n")
        run = self.congo("bench", "--tag", "slow", cwd=pkg, ok=False)
        self.assertNotEqual(run.returncode, 0)
        self.assertIn("first: timed out after 1 seconds", run.stdout + run.stderr)
        write(pkg / "bench" / "first.timeout", "soon\n")
        bad = self.congo("bench", "--tag", "bad", cwd=pkg, ok=False)
        self.assertIn("must hold one positive whole number", bad.stderr)

    def test_bench_without_a_bench_folder_says_so(self):
        pkg = self.benched(self.root)
        shutil.rmtree(pkg / "bench")
        run = self.congo("bench", cwd=pkg, ok=False)
        self.assertNotEqual(run.returncode, 0)
        self.assertIn("has no bench folder", run.stderr)

    def counter(self, root: Path) -> Path:
        """A library in no registry, with one function; a test of it that
        passes, one whose expected output is wrong, and one that ends with the
        status its .exit file names; an example that builds and one that does
        not."""
        pkg = root / "counter"
        write(pkg / "congo.toml",
              '[package]\nname = "counter"\nversion = "0.1.0"\noutput = "library"\n')
        write(pkg / "src" / "counter.cone", """
            mod counter;

            pub fn twice(n: i64) i64 {
              n * 2i64
            }
            """)
        test = """
            mod {name};

            import stdio use *;
            import counter;

            fn main() i32 {{
              printInt(counter.twice({n}i64));
              printStr("\\n");
              {status}
            }}
            """
        write(pkg / "tests" / "doubles.cone", test.format(name="doubles", n=21, status="0i32"))
        write(pkg / "tests" / "doubles.out", "42\n")
        write(pkg / "tests" / "wrong.cone", test.format(name="wrong", n=2, status="0i32"))
        write(pkg / "tests" / "wrong.out", "5\n")
        # twice(1) + 1 is 3, the status main returns
        write(pkg / "tests" / "status.cone",
              test.format(name="status", n=4, status="i32.from(counter.twice(1i64) + 1i64)"))
        write(pkg / "tests" / "status.out", "8\n")
        write(pkg / "tests" / "status.exit", "3\n")
        write(pkg / "examples" / "show.cone", test.format(name="show", n=5, status="0i32"))
        write(pkg / "examples" / "broken.cone", """
            mod broken;

            import counter;

            fn main() i32 {
              counter.thrice(1i64);
              0i32
            }
            """)
        return pkg

    def test_tests_run_against_the_include_file(self):
        pkg = self.counter(self.root)
        run = self.congo("test", cwd=pkg, ok=False)
        self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
        out = run.stdout
        self.assertIn("test doubles ... ok", out)
        self.assertIn("test status ... ok", out)
        self.assertIn("test wrong ... FAILED", out)
        # The diff of the wrong one: 5 expected, twice(2) printed
        self.assertIn("output differs:", out)
        self.assertRegex(out, r"\n\s*-5\n\s*\+4\n")
        self.assertIn("example show ... built", out)
        self.assertIn("example broken ... FAILED to build", out)
        self.assertIn("counter: 3 tests: 2 passed, 1 failed; 2 examples: 1 built,"
                      " 1 failed to build", out)
        self.assertIn("counter: test wrong", run.stderr)
        self.assertIn("counter: example broken", run.stderr)
        # counter is in no registry: the tests found it as the package under
        # test, compiled on its own as a library, and each was compiled against
        # the include file that compile generated, then linked with its object
        build = pkg / "build" / "debug"
        self.assertIn("pub extern fn twice(n: i64) i64;", (build / "counter.cone").read_text())
        desc = (build / "tests" / "doubles" / "doubles.conebuild").read_text()
        self.assertRegex(desc, r'import counter: ".*/build/debug/counter\.cone"')
        self.assertTrue((build / "tests" / "doubles" / f"doubles{congo.EXE_EXT}").is_file())
        self.assertFalse((build / "examples" / "broken" / f"broken{congo.EXE_EXT}").exists())

    def test_no_run_builds_tests_and_examples_and_runs_none(self):
        pkg = self.counter(self.root)
        write(pkg / "tests" / "bad.cone", """
            mod bad;

            import counter;

            fn main() i32 {
              counter.thrice(1i64);
              0i32
            }
            """)
        write(pkg / "tests" / "bad.out", "\n")
        run = self.congo("test", "--no-run", cwd=pkg, ok=False)
        self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
        out = run.stdout
        # 'wrong' would fail a run; built only, it is fine. Nothing says ok or passed
        self.assertIn("test doubles ... built", out)
        self.assertIn("test wrong ... built", out)
        self.assertIn("test status ... built", out)
        self.assertIn("test bad ... FAILED to build", out)
        self.assertIn("example show ... built", out)
        self.assertIn("example broken ... FAILED to build", out)
        self.assertNotRegex(out, r"test \w+ \.\.\. ok")
        self.assertNotIn("passed", out)
        self.assertIn("counter: 4 tests: 3 built, 1 failed to build; 2 examples: 1 built,"
                      " 1 failed to build; nothing ran (--no-run)", out)
        self.assertIn("counter: test bad", run.stderr)
        # the test program was linked, and no run left its mark
        build = pkg / "build" / "debug" / "tests"
        self.assertTrue((build / "doubles" / f"doubles{congo.EXE_EXT}").is_file())

    def test_clean_passed_deletes_what_passed_and_keeps_what_failed(self):
        pkg = self.counter(self.root)
        tests = pkg / "build" / "debug" / "tests"
        examples = pkg / "build" / "debug" / "examples"
        # Without the switch, every folder stays
        plain = self.congo("test", cwd=pkg, ok=False)
        for folder in (tests / "doubles", tests / "wrong", tests / "status", examples / "show"):
            self.assertTrue(folder.is_dir(), folder)
        run = self.congo("test", "--clean-passed", cwd=pkg, ok=False)
        # The result is the same with it as without
        self.assertEqual((run.returncode, plain.returncode), (1, 1), run.stdout + run.stderr)
        self.assertIn("test doubles ... ok", run.stdout)
        self.assertIn("test wrong ... FAILED", run.stdout)
        self.assertFalse((tests / "doubles").exists())
        self.assertFalse((tests / "status").exists())
        self.assertFalse((examples / "show").exists())
        self.assertTrue((tests / "wrong" / f"wrong{congo.EXE_EXT}").is_file())
        self.assertTrue((examples / "broken").is_dir())
        # With --no-run, what built is deleted ('wrong' builds)
        self.congo("test", "--no-run", "--clean-passed", cwd=pkg, ok=False)
        self.assertFalse((tests / "wrong").exists())
        self.assertFalse((examples / "show").exists())
        self.assertTrue((examples / "broken").is_dir())

    def test_a_test_has_expected_files_of_its_own_for_a_host(self):
        # tests/<name>.<host>.out (and .err) is compared in place of
        # tests/<name>.out where it exists for the running host, as the
        # compiler suite's run.py does; another host's file is not looked at
        pkg = self.root / "perhost"
        write(pkg / "congo.toml",
              '[package]\nname = "perhost"\nversion = "0.1.0"\noutput = "library"\n')
        write(pkg / "src" / "perhost.cone", """
            mod perhost;

            pub fn one() i64 {
              1i64
            }
            """)
        write(pkg / "tests" / "says.cone", """
            mod says;

            import stdio use *;
            import perhost;

            fn main() i32 {
              printInt(perhost.one());
              printStr(" on this host\\n");
              eprintStr("note\\n");
              0i32
            }
            """)
        other = "macos" if congo.HOST_OS != "macos" else "windows"
        write(pkg / "tests" / "says.out", "plain file, wrong here\n")
        write(pkg / "tests" / f"says.{congo.HOST_OS}.out", "1 on this host\n")
        write(pkg / "tests" / f"says.{other}.out", "another host's file\n")
        write(pkg / "tests" / "says.err", "plain file, wrong here\n")
        write(pkg / "tests" / f"says.{congo.HOST_OS}.err", "note\n")
        run = self.congo("test", cwd=pkg, ok=False)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn("test says ... ok", run.stdout)
        # With the host's files gone, the plain ones are compared, and fail
        (pkg / "tests" / f"says.{congo.HOST_OS}.out").unlink()
        (pkg / "tests" / f"says.{congo.HOST_OS}.err").unlink()
        run = self.congo("test", cwd=pkg, ok=False)
        self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
        self.assertIn("test says ... FAILED", run.stdout)
        self.assertIn("plain file, wrong here", run.stdout)

    def test_a_package_exports_an_actor(self):
        # A library declaring a public actor and a private one: its include file
        # holds each actor whole, the importer generates their declarations
        # again, and its instances of the actors package's generics reach the
        # functions the library's object exports for them. The two actors'
        # lines are ordered by their messages, not by luck: Hidden is handed
        # the Pinger and pings it after printing, so the Pinger's last message,
        # and so its final, comes after Hidden's line
        pkg = self.root / "pinger"
        write(pkg / "congo.toml",
              '[package]\nname = "pinger"\nversion = "0.1.0"\noutput = "library"\n')
        write(pkg / "src" / "pinger.cone", """
            mod pinger;

            import stdio use *;
            import actors;

            pub actor Pinger {
              count: u64;

              pub fn init(self: &new, start: u64) {
                *self = Self(count: start);
              }

              pub async fn ping(self, n: u64) {
                count = count + n;
              }

              fn final(self: &uni) {
                printStr("pinger "); printUInt(count); printStr("\\n");
              }
            }

            actor Hidden {
              pub async fn hello(self, n: u64, p: Pinger) {
                printStr("hidden "); printUInt(n); printStr("\\n");
                p.ping(n);
              }
            }

            pub fn useHidden(p: Pinger) {
              let h = Hidden();
              h.hello(3u64, p);
            }
            """)
        write(pkg / "tests" / "useit.cone", """
            mod useit;

            import pinger;
            import actors;

            fn main() {
              initAll();
              {
                let p = pinger.Pinger(5u64);
                p.ping(10u64);
                pinger.useHidden(p);
              }
              finalAll();
            }
            """)
        write(pkg / "tests" / "useit.out", "hidden 3\npinger 18\n")
        run = self.congo("test", cwd=pkg)
        self.assertIn("test useit ... ok", run.stdout)
        include = (pkg / "build" / "debug" / "pinger.cone").read_text()
        self.assertIn("pub actor Pinger {", include)
        self.assertIn("actor Hidden {", include)

    def test_a_public_actor_keeps_its_states_private_names_private(self):
        # The include file holds a public actor whole, state and bodies, so the
        # private names those name go in beside it, private still: a struct
        # (with a private method) and an enum its state holds, a struct only
        # its state's field names, and a function its behaviour calls. The importer generates the actor again and
        # links against the library's object for the private ones. By hand:
        # add(1) keeps Entry(101), weight 202; add(2) keeps Entry(102), weight
        # 204; the final prints 202 + 204 = 406
        pkg = self.root / "tally"
        write(pkg / "congo.toml",
              '[package]\nname = "tally"\nversion = "0.1.0"\noutput = "library"\n')
        write(pkg / "src" / "tally.cone", """
            mod tally;

            import stdio use *;
            import actors;
            import collections use *;

            enum Kind {
              Small;
              Large;
            }

            struct Entry {
              n: u64;
              kind: Kind;

              fn weight(self: &) u64 {
                n * 2u64
              }
            }

            fn scale(n: u64) u64 {
              n + 100u64
            }

            pub actor Tally {
              entries: List[Entry];
              total: u64;

              pub fn init(self: &new) {
                *self = Self(entries: List[Entry](), total: 0u64);
              }

              pub async fn add(self, n: u64) {
                entries.push(Entry(scale(n), Kind.Large));
                total = total + entries[entries.len() - 1usize].weight();
              }

              fn final(self: &uni) {
                printStr("tally "); printUInt(total); printStr("\\n");
              }
            }

            struct Mark {
              at: u64;
            }

            // Mark is named only by the state's field: the implicit initializer
            // is the module's own, so a function makes the actor
            pub actor Stamp {
              last: Mark;

              pub async fn touch(self) {
                last = Mark(last.at + 1u64);
              }
            }

            pub fn stamp() Stamp {
              Stamp(Mark(0u64))
            }
            """)
        write(pkg / "tests" / "useit.cone", """
            mod useit;

            import tally;
            import actors;

            fn main() {
              initAll();
              {
                let t = tally.Tally();
                t.add(1u64);
                t.add(2u64);
                let s = tally.stamp();
                s.touch();
              }
              finalAll();
            }
            """)
        write(pkg / "tests" / "useit.out", "tally 406\n")
        run = self.congo("test", cwd=pkg)
        self.assertIn("test useit ... ok", run.stdout)
        include = (pkg / "build" / "debug" / "tally.cone").read_text()
        self.assertIn("pub actor Tally {", include)
        self.assertIn("\nstruct Entry {", include)
        self.assertIn("\nenum Kind {", include)
        self.assertIn("\nstruct Mark {", include)
        self.assertNotIn("pub struct Entry", include)
        self.assertNotIn("pub struct Mark", include)

    def test_a_non_ascii_diff_to_a_pipe(self):
        # Congo's stdout here is a pipe, which Python would write in the
        # locale's code page (1252 on Windows) unless told otherwise: a diff
        # holding a character outside it raised UnicodeEncodeError. Congo
        # writes UTF-8 whatever the locale, so the diff arrives whole
        pkg = self.counter(self.root)
        write(pkg / "tests" / "accent.cone", """
            mod accent;

            import stdio use *;
            import counter;

            fn main() i32 {
              printStr("caf\\u00e9 \\u65e5\\u672c\\n");
              0i32
            }
            """)
        write(pkg / "tests" / "accent.out", "cafe 日本\n")
        env = dict(self.env)
        for name in ("PYTHONIOENCODING", "PYTHONUTF8"):
            env.pop(name, None)
        run = subprocess.run([*CONGO, "test", "accent"], cwd=pkg, env=env,
                             capture_output=True)
        out = run.stdout.decode("utf-8").replace("\r\n", "\n")
        err = run.stderr.decode("utf-8").replace("\r\n", "\n")
        self.assertEqual(run.returncode, 1, out + err)
        self.assertNotIn("Traceback", err)
        self.assertIn("test accent ... FAILED", out)
        self.assertRegex(out, "\n\\s*-cafe 日本\n\\s*\\+café 日本\n")
        self.assertIn("counter: test accent", err)

    def test_a_filter_and_an_exit_status(self):
        pkg = self.counter(self.root)
        run = self.congo("test", "doubles", cwd=pkg)
        self.assertIn("test doubles ... ok", run.stdout)
        self.assertNotIn("wrong", run.stdout)
        self.assertNotIn("example show", run.stdout)
        self.assertIn("1 test: 1 passed, 0 failed; 0 examples", run.stdout)
        # Without its .exit file, status's 3 is a failure
        (pkg / "tests" / "status.exit").unlink()
        run = self.congo("test", "status", cwd=pkg, ok=False)
        self.assertIn("test status ... FAILED", run.stdout)
        self.assertIn("exited 3, expected 0", run.stdout)
        self.assertNotIn("output differs", run.stdout)
        run = self.congo("test", "nosuch", cwd=pkg, ok=False)
        self.assertIn("no test or example has 'nosuch' in its name", run.stderr)

    def test_a_test_named_for_a_keyword(self):
        # Its 'mod' line names it for its file, as a test's does, and the word
        # is a keyword: Congo says so, naming the file, and writes no build
        # description the compiler could not read
        pkg = self.counter(self.root)
        write(pkg / "tests" / "use.cone", "mod use;\n\nfn main() i32 {\n  0i32\n}\n")
        write(pkg / "tests" / "use.out", "\n")
        run = self.congo("test", "use", cwd=pkg, ok=False)
        self.assertIn("test use ... FAILED", run.stdout)
        self.assertIn("use.cone: 'mod use': 'use' is a Cone keyword, and a keyword cannot"
                      " name a package or a module; rename the module", run.stdout)
        self.assertNotIn("Error 1129", run.stdout)
        self.assertFalse((pkg / "build" / "debug" / "tests" / "use" / "use.conebuild").exists())

    def test_bless_writes_only_what_is_missing(self):
        pkg = self.counter(self.root)
        (pkg / "tests" / "doubles.out").unlink()
        run = self.congo("test", "doubles", cwd=pkg, ok=False)
        self.assertIn("no expected output", run.stdout)
        run = self.congo("test", "--bless", cwd=pkg, ok=False)
        self.assertIn("blessed", run.stdout)
        self.assertIn("check it by hand against the source", run.stdout)
        self.assertEqual((pkg / "tests" / "doubles.out").read_bytes(), b"42\n")
        # An expected file already there is compared, never rewritten
        self.assertIn("test wrong ... FAILED", run.stdout)
        self.assertEqual((pkg / "tests" / "wrong.out").read_text(), "5\n")
        # ... and says so, once per kept file
        self.assertIn("kept the existing expected file", run.stdout)
        self.assertIn("wrong.out; delete it to re-bless", run.stdout)
        self.assertNotIn("doubles.out; delete it", run.stdout)
        # Without --bless nothing is said
        run = self.congo("test", "doubles", cwd=pkg)
        self.assertNotIn("kept the existing", run.stdout)

    def quiet_packages(self, root: Path) -> Path:
        """A folder of two packages: qone has a test 'steady' and a quiet one,
        'timing'; qtwo has a test 'other'."""
        folder = root / "quietpkgs"
        test = """
            mod {name};

            import stdio use *;

            fn main() i32 {{
              printStr("{name}\\n");
              0i32
            }}
            """
        for pkg_name, quiet, names in (("qone", '\nquiet = ["timing"]', ("steady", "timing")),
                                       ("qtwo", "", ("other",))):
            pkg = folder / pkg_name
            write(pkg / "congo.toml", f'[package]\nname = "{pkg_name}"\nversion = "0.1.0"\n'
                                      f'output = "library"{quiet}\n')
            write(pkg / "src" / f"{pkg_name}.cone", f"mod {pkg_name};\n")
            for name in names:
                write(pkg / "tests" / f"{name}.cone", test.format(name=name))
                write(pkg / "tests" / f"{name}.out", f"{name}\n")
        return folder

    def test_quiet_tests_run_after_the_others_and_alone(self):
        folder = self.quiet_packages(self.root)
        run = self.congo("test", cwd=folder)
        out = run.stdout
        # Over several packages: every other test of every package first, the
        # quiet one after them all, by itself
        # (the two packages' own tests may run at once, in either order)
        timing = out.index("test timing ... ok")
        for n in ("steady", "other"):
            self.assertLess(out.index(f"test {n} ... ok"), timing, out)
        self.assertEqual(out.count("test timing ... ok"), 1, out)
        self.assertIn("2 packages: 3 tests: 3 passed", out)
        # One package: the quiet test runs last in it
        run = self.congo("test", cwd=folder / "qone")
        self.assertLess(run.stdout.index("test steady ... ok"),
                        run.stdout.index("test timing ... ok"), run.stdout)
        # A named test is run as it always was
        run = self.congo("test", "timing", cwd=folder)
        self.assertIn("test timing ... ok", run.stdout)
        self.assertNotIn("test steady", run.stdout)

    def test_os_names_the_systems_a_package_runs_on(self):
        # [package] os: a package for another system is skipped, with a Result
        # line that says so and no count; windows and linux are claimed where
        # os is not written; a bad os is refused
        folder = self.quiet_packages(self.root)
        other = "macos" if sys.platform != "darwin" else "windows"
        toml = folder / "qtwo" / "congo.toml"
        base = re.sub(r"(?m)^os = .*\n", "", toml.read_text(encoding="utf-8"))
        write(toml, base + f'os = ["{other}"]\n')
        run = self.congo("test", cwd=folder)
        self.assertIn(f"qtwo: skipped, [package] os is {other} and this is", run.stdout)
        self.assertIn("2 packages: 2 tests: 2 passed", run.stdout)
        self.assertNotIn("test other", run.stdout)
        run = self.congo("test", cwd=folder / "qtwo")
        self.assertIn("qtwo: skipped", run.stdout)
        # os naming the host runs the package, whatever else it lists
        here = {"win32": "windows", "darwin": "macos"}.get(sys.platform, "linux")
        write(toml, base + f'os = ["{other}", "{here}"]\n')
        run = self.congo("test", cwd=folder / "qtwo")
        self.assertIn("test other ... ok", run.stdout)
        for bad in ('os = []', 'os = ["bsd"]', 'os = "linux"'):
            write(toml, base + bad + "\n")
            run = self.congo("test", cwd=folder / "qtwo", ok=False)
            self.assertIn("[package] os must be a list of the systems", run.stderr)

    def test_quiet_class_runs_only_when_the_parallel_phase_is_over(self):
        """The mechanism for timing-sensitive tests: whatever the job count, a
        quiet test starts only after every package has ended (its Result line
        printed) and its examples are built, and is announced as running alone."""
        folder = self.quiet_packages(self.root)
        write(folder / "qone" / "examples" / "demo.cone", """
            mod demo;

            fn main() i32 {
              0i32
            }
            """)
        for jobs in ("1", "2", "4"):
            out = self.congo("test", *(("--jobs", jobs) if jobs else ()), cwd=folder).stdout
            timing = out.index("test timing ... ok")
            quiet_line = out.index("Quiet")
            self.assertLess(quiet_line, timing, out)
            self.assertEqual(out.count("test timing ... ok"), 1, out)
            self.assertEqual(out.count("Result qone"), 1, out)
            self.assertEqual(out.count("Result qtwo"), 1, out)
            for what in ("Result qone", "Result qtwo", "test steady ... ok",
                         "test other ... ok", "example demo ... built"):
                self.assertLess(out.index(what), quiet_line, f"--jobs {jobs}: {what}\n{out}")
            self.assertIn("one at a time", out[quiet_line:timing])

    def test_only_tests_the_named_packages_of_a_folder(self):
        folder = self.quiet_packages(self.root)
        out = self.congo("test", "--only", "qtwo", cwd=folder).stdout
        self.assertIn("Result qtwo", out)
        self.assertNotIn("Result qone", out)
        out = self.congo("test", "--only", "qone,qtwo", cwd=folder).stdout
        self.assertIn("2 packages: 3 tests: 3 passed", out)
        run = self.congo("test", "--only", "qone,nosuch,alsonot", cwd=folder, ok=False)
        self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
        self.assertIn("nosuch, alsonot", run.stdout + run.stderr)
        self.assertNotIn("Result qone", run.stdout)

    def test_quiet_names_a_test_that_exists(self):
        folder = self.quiet_packages(self.root)
        write(folder / "qone" / "congo.toml",
              '[package]\nname = "qone"\nversion = "0.1.0"\noutput = "library"\n'
              'quiet = ["nosuch"]\n')
        run = self.congo("test", cwd=folder / "qone", ok=False)
        self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
        self.assertIn("quiet names 'nosuch'", run.stdout + run.stderr)

    def test_bless_makes_the_exit_file_match_the_run(self):
        pkg = self.counter(self.root)
        tests = pkg / "tests"
        # A test that once ended with 1 and now ends with 0: blessing it again
        # (its .out deleted) removes the stale .exit, or the next run would fail
        (tests / "doubles.exit").write_text("1\n")
        (tests / "doubles.out").unlink()
        run = self.congo("test", "doubles", "--bless", cwd=pkg)
        self.assertIn("blessed", run.stdout)
        self.assertIn("removed the stale", run.stdout)
        self.assertEqual((tests / "doubles.out").read_bytes(), b"42\n")
        self.assertFalse((tests / "doubles.exit").exists())
        self.congo("test", "doubles", cwd=pkg)
        # One that ends with a status gets its .exit written, over a stale one
        (tests / "status.exit").write_text("9\n")
        (tests / "status.out").unlink()
        run = self.congo("test", "status", "--bless", cwd=pkg)
        self.assertIn("status.exit", run.stdout)
        self.assertNotIn("removed the stale", run.stdout)
        self.assertEqual((tests / "status.exit").read_text(), "3\n")
        self.congo("test", "status", cwd=pkg)

    def test_a_test_has_its_own_time_limit_and_a_stopped_one_keeps_its_stderr(self):
        """tests/<name>.timeout holds a test's seconds. A test that writes 45
        lines to stderr and then sleeps on is stopped by its 10 s limit, with
        the last 40 lines in Congo's output; a test that ends passes under its
        own limit; a .timeout that is no positive whole number fails the test
        with its path.

        The limit is above what a program usually takes to start on a loaded
        machine. Such a machine can still hold a new program in its loader past
        it, before it prints anything, so a stopped run without the last line is
        tried again with a longer limit."""
        pkg = self.root / "sleepy"
        write(pkg / "congo.toml",
              '[package]\nname = "sleepy"\nversion = "0.1.0"\noutput = "library"\n')
        write(pkg / "src" / "sleepy.cone", "mod sleepy;\n\npub fn one() i64 {\n  1i64\n}\n")
        write(pkg / "tests" / "nap.cone", """
            mod nap;

            import stdio use *;
            import thread;
            import time;

            fn main() i32 {
              eprintStr("nap: the first line\\n");
              var i = 0i32;
              while i < 43i32 {
                eprintStr("nap: another line\\n");
                i = i + 1i32;
              }
              eprintStr("nap: about to sleep\\n");
              // Far longer than the limit, which is what ends it
              thread.sleep(time.Duration.fromSeconds(600));
              0i32
            }
            """)
        write(pkg / "tests" / "nap.out", "")
        for limit in (10, 30, 120):
            write(pkg / "tests" / "nap.timeout", "%d\n" % limit)
            stopped = self.congo("test", "nap", cwd=pkg, ok=False)
            self.assertNotEqual(stopped.returncode, 0)
            self.assertIn("timed out after %d seconds" % limit, stopped.stdout)
            if "nap: about to sleep" in stopped.stdout:
                break
        # 45 lines written, the last 40 kept
        self.assertIn("(5 earlier lines left out)", stopped.stdout)
        self.assertNotIn("nap: the first line", stopped.stdout)
        self.assertEqual(stopped.stdout.count("nap: another line"), 39)
        self.assertIn("nap: about to sleep", stopped.stdout)
        write(pkg / "tests" / "quick.cone", """
            mod quick;

            import stdio use *;
            import sleepy;

            fn main() i32 {
              printInt(sleepy.one());
              printStr("\\n");
              0i32
            }
            """)
        write(pkg / "tests" / "quick.out", "1\n")
        write(pkg / "tests" / "quick.timeout", "30\n")
        passed = self.congo("test", "quick", cwd=pkg)
        self.assertIn("test quick ... ok", passed.stdout)
        for bad in ("0\n", "2.5\n", "soon\n", ""):
            write(pkg / "tests" / "nap.timeout", bad)
            refused = self.congo("test", "nap", cwd=pkg, ok=False)
            self.assertNotEqual(refused.returncode, 0)
            self.assertIn("nap.timeout must hold one positive whole number", refused.stdout)

    def halver(self, root: Path) -> Path:
        """A library whose one function checks its argument in a debug build
        only; a test of it that passes in either build, and one, marked
        debug-only by its .debug file, that breaks the check."""
        pkg = root / "halver"
        write(pkg / "congo.toml",
              '[package]\nname = "halver"\nversion = "0.1.0"\noutput = "library"\n')
        # The check is on line 4 of the file, which the panic names
        write(pkg / "src" / "halver.cone",
              "mod halver;\n"
              "\n"
              "pub fn half(n: i64) i64 {\n"
              '  assertDebugMsg(n % 2i64 == 0i64, "only an even number halves");\n'
              "  n / 2i64\n"
              "}\n")
        test = """
            mod {name};

            import stdio use *;
            import halver;

            fn main() i32 {{
              printInt(halver.half({n}i64));
              printStr("\\n");
              0i32
            }}
            """
        write(pkg / "tests" / "even.cone", test.format(name="even", n=8))
        write(pkg / "tests" / "even.out", "4\n")
        write(pkg / "tests" / "odd.cone", test.format(name="odd", n=7))
        write(pkg / "tests" / "odd.debug", "")
        return pkg

    def test_a_debug_only_test(self):
        """Covers tools/congo (test.cone under CONGO_EXE): a test marked debug
        only is not built or run by 'test --release', and runs in a debug one."""
        pkg = self.halver(self.root)
        # Released, it is not built or run, and so --bless writes nothing for
        # it: a release build would not panic, and its status is not the
        # test's. The run still succeeds
        run = self.congo("test", "--release", "--bless", cwd=pkg)
        self.assertIn("test even ... ok", run.stdout)
        self.assertIn("test odd ... skipped (debug only)", run.stdout)
        self.assertIn("halver: 2 tests: 1 passed, 0 failed, 1 skipped (debug only);"
                      " 0 examples: 0 built, 0 failed to build", run.stdout)
        for suffix in (".out", ".exit", ".err"):
            self.assertFalse((pkg / "tests" / f"odd{suffix}").exists(), suffix)
        self.assertFalse((pkg / "build" / "release-nolto" / "tests" / "odd").exists())
        # In a debug build it runs as any test does: blessed, it panics, so its
        # status is written beside its output
        run = self.congo("test", "--bless", cwd=pkg)
        self.assertIn("test odd ... ok", run.stdout)
        self.assertIn("blessed", run.stdout)
        self.assertNotIn("skipped", run.stdout)
        self.assertIn("halver: 2 tests: 2 passed, 0 failed; 0 examples", run.stdout)
        self.assertNotEqual((pkg / "tests" / "odd.exit").read_text().strip(), "0")
        # With the panic's line expected on stderr, it passes in debug ...
        write(pkg / "tests" / "odd.err",
              "panic at halver.cone:4: only an even number halves\n")
        run = self.congo("test", cwd=pkg)
        self.assertIn("test odd ... ok", run.stdout)
        # ... and a wrong one fails: the test ran
        write(pkg / "tests" / "odd.err", "panic at halver.cone:4: something else\n")
        run = self.congo("test", "odd", cwd=pkg, ok=False)
        self.assertIn("test odd ... FAILED", run.stdout)
        self.assertIn("stderr differs:", run.stdout)
        # Released, the name filter finds it, and skipping it is not a failure
        run = self.congo("test", "odd", "--release", cwd=pkg)
        self.assertIn("test odd ... skipped (debug only)", run.stdout)
        self.assertIn("halver: 1 test: 0 passed, 0 failed, 1 skipped (debug only);",
                      run.stdout)
        self.assertNotIn("no test or example has", run.stderr)

    def test_a_crashing_test_leaves_a_record_and_a_passing_one_none(self):
        """With CONE_HANG_DIR set, a test that dies of a bad dereference (an
        access violation; SIGSEGV) leaves crash-<label>-*.txt there, naming
        the exception, the fault's function in every thread's stack, and a
        minidump (Windows) or the apport report (Linux); the test's verdict is
        what it was, and its last stderr lines are in Congo's output. A
        passing test leaves none, and neither does a test that ends in a
        panic on purpose (its .exit says so)."""
        pkg = self.halver(self.root)             # even passes; odd panics on purpose, in debug
        with open(pkg / "src" / "halver.cone", "a", encoding="utf-8", newline="\n") as src:
            src.write("\npub fn poke(p: *i64) i64 {\n  *p\n}\n\n"
                      "pub fn pokeBadPointer() i64 {\n  poke(8usize as *i64)\n}\n")
        write(pkg / "tests" / "crash.cone", """
            mod crash;

            import stdio use *;
            import halver;

            fn main() i32 {
              each i in 0usize ..< 60usize {
                eprintStr("noise\\n");
              }
              eprintStr("crash: about to poke\\n");
              printInt(halver.pokeBadPointer());
              printStr("\\n");
              0i32
            }
            """)
        write(pkg / "tests" / "crash.out", "0\n")
        write(pkg / "tests" / "odd.exit", "3221226505\n")      # a panic: -6 (SIGABRT) off Windows
        write(pkg / "tests" / "odd.out", "")
        hangs = self.root / "hangs"
        self.env["CONE_HANG_DIR"] = str(hangs)
        run = self.congo("test", cwd=pkg, ok=False)
        self.assertIn("test crash ... FAILED", run.stdout)
        self.assertIn("test even ... ok", run.stdout)
        self.assertIn("test odd ... ok", run.stdout)       # a panic its .exit expects
        self.assertIn("crash: about to poke", run.stdout)  # the stderr tail, as a stopped test's:
        self.assertIn("(21 earlier lines left out)", run.stdout)       # its last 40 lines
        self.assertIn("exited " + ("3221225477" if IS_WINDOWS else "-11") + ", expected 0", run.stdout)
        records = sorted(hangs.glob("crash-*.txt"))
        self.assertEqual(len(records), 1, [p.name for p in records])
        self.assertTrue(records[0].name.startswith("crash-halver-crash-"), records[0].name)
        self.assertIn(f"crash record: {records[0]}", run.stdout)
        text = records[0].read_text(encoding="utf-8")
        if IS_WINDOWS:
            self.assertIn("exception code 0xc0000005", text)
            self.assertIn("access violation: read of address 0x8", text)
            self.assertIn("(FAULTING)", text)
            self.assertIn("poke", text.split("--- thread", 2)[1])        # the faulting thread's stack
            self.assertIn("pokeBadPointer", text)
            self.assertEqual(len(list(hangs.glob("crash-*.dmp"))), 1)
        else:
            if "no core" in text or "neither gdb nor lldb" in text:
                self.skipTest("no core can be read on this box:\n" + text)
            self.assertIn("killed by signal 11", text)
            self.assertIn("poke", text)
            self.assertIn("pokeBadPointer", text)
        # A passing run adds nothing
        for old in hangs.glob("crash-*"):
            old.unlink()
        run = self.congo("test", "even", cwd=pkg)
        self.assertIn("test even ... ok", run.stdout)
        self.assertEqual(list(hangs.glob("crash-*")), [])

    def test_a_hung_test_leaves_a_record_with_every_threads_stack(self):
        """With CONE_HANG_DIR set, a test stopped for its time leaves
        <label>-<head>-<time>.txt there (process, label and repo lines, the
        threads, and each thread's stack) and, on Windows, a .dmp minidump;
        the verdict is as without. Unset, nothing is written."""
        pkg = self.root / "sleepy2"
        write(pkg / "congo.toml",
              '[package]\nname = "sleepy2"\nversion = "0.1.0"\noutput = "library"\n')
        write(pkg / "src" / "sleepy2.cone", "mod sleepy2;\n\npub fn one() i64 {\n  1i64\n}\n")
        write(pkg / "tests" / "nap.cone", """
            mod nap;

            import stdio use *;
            import thread;
            import time;

            fn main() i32 {
              eprintStr("nap: about to sleep\\n");
              thread.sleep(time.Duration.fromSeconds(600));
              0i32
            }
            """)
        write(pkg / "tests" / "nap.out", "")
        write(pkg / "tests" / "nap.timeout", "10\n")
        hangs = self.root / "hangs2"
        self.env["CONE_HANG_DIR"] = str(hangs)
        run = self.congo("test", "nap", cwd=pkg, ok=False)
        self.assertIn("timed out after 10 seconds", run.stdout)
        records = sorted(hangs.glob("sleepy2-nap-*.txt"))
        self.assertEqual(len(records), 1, [p.name for p in records])
        text = records[0].read_text(encoding="utf-8")
        self.assertRegex(text, r"(?m)^process \d+$")
        self.assertIn("label sleepy2-nap", text)
        self.assertRegex(text, r"(?m)^repo ")
        if IS_WINDOWS:
            self.assertRegex(text, r"(?m)^threads \d+$")
            self.assertRegex(text, r"(?m)^thread \d+ started ")
            self.assertIn("minidump: written", text)
            self.assertIn("--- thread", text)
            self.assertEqual(len(list(hangs.glob("sleepy2-nap-*.dmp"))), 1)
        else:
            if congo.HOST_OS == "macos":
                self.assertIn("sample:", text)
                self.assertIn("Call graph:", text)
            else:
                self.assertTrue("gdb:" in text or "gdb is not installed" in text, text)
        # Unset, nothing is written
        for old in hangs.glob("*"):
            old.unlink()
        del self.env["CONE_HANG_DIR"]
        self.congo("test", "nap", cwd=pkg, ok=False)
        self.assertEqual(list(hangs.glob("*")), [])

    def test_a_panics_backtrace_is_named_and_not_compared(self):
        # Congo sets CONE_BACKTRACE for each test it runs, so a panic writes a
        # 'stack backtrace:' block. Its addresses are no part of what a .err
        # file pins, so the panic's line alone passes; where a test fails, the
        # block is shown with the functions named
        pkg = self.root / "boomer"
        write(pkg / "congo.toml",
              '[package]\nname = "boomer"\nversion = "0.1.0"\noutput = "library"\n')
        write(pkg / "src" / "boomer.cone", "mod boomer;\n\npub fn one() i64 { 1i64 }\n")
        write(pkg / "tests" / "deep.cone", """
            mod deep;

            import stdio use *;

            fn third(n: i32) i32 {
              if n > 0 { panic("three calls down"); }
              n + 1
            }

            fn second(n: i32) i32 { third(n) + 1 }

            fn first(n: i32) i32 { second(n) + 1 }

            fn main() {
              printStr("before\\n");
              printInt(i64.from(first(1i32)));
            }
            """)
        write(pkg / "tests" / "deep.out", "before\n")
        # Nothing yet says it should end this way: it fails, and says where
        run = self.congo("test", cwd=pkg, ok=False)
        self.assertIn("test deep ... FAILED", run.stdout)
        self.assertIn("panic at deep.cone:6: three calls down", run.stdout)
        self.assertIn("stack backtrace:", run.stdout)
        symbolised = re.findall(r"^\s+\d+: (\w+) at deep\.cone:\d+", run.stdout, re.M)
        if symbolised:
            for name in ("third", "second", "first"):
                self.assertIn(name, symbolised)
        else:
            # No symbolizer here: the frames are raw, and one note says why
            self.assertRegex(run.stdout, r"\d+: 0x[0-9a-f]+ \S+\+0x[0-9a-f]+")
            self.assertIn("no symbolizer", run.stdout)
        # Blessed, it has its status; with the panic's line pinned it passes,
        # the frames not being compared
        (pkg / "tests" / "deep.out").unlink()
        self.congo("test", "--bless", cwd=pkg)
        self.assertTrue((pkg / "tests" / "deep.exit").is_file())
        write(pkg / "tests" / "deep.err", "panic at deep.cone:6: three calls down\n")
        run = self.congo("test", cwd=pkg)
        self.assertIn("test deep ... ok", run.stdout)
        self.assertNotIn("stack backtrace", run.stdout)

    def test_a_package_of_debug_only_tests(self):
        # Every test debug-only: in a release test, each is skipped and the
        # run succeeds, for the package and for a folder of packages
        shelf = self.root / "shelf"
        pkg = self.halver(shelf)
        (pkg / "tests" / "even.cone").unlink()
        run = self.congo("test", "--release", cwd=pkg)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn("test odd ... skipped (debug only)", run.stdout)
        self.assertIn("halver: 1 test: 0 passed, 0 failed, 1 skipped (debug only);"
                      " 0 examples: 0 built, 0 failed to build", run.stdout)
        self.assertNotIn("failed:", run.stderr)
        self.congo("new", "plain", str(shelf / "plain"), "--lib", cwd=self.root)
        run = self.congo("test", "--release", cwd=shelf)
        self.assertIn("2 packages: 1 test: 0 passed, 0 failed, 1 skipped (debug only);"
                      " 0 examples: 0 built, 0 failed to build", run.stdout)

    def test_a_program_whose_library_is_missing_is_skipped(self):
        # A test or example that links a library this machine lacks is skipped,
        # saying which package needs it, and counted neither passed nor failed;
        # the rest run. build and run fail as before
        packages = self.root / "cpkgs"
        heavy = packages / "heavy"
        head = '[package]\nname = "heavy"\nversion = "0.1.0"\noutput = "library"\n'
        write(heavy / "congo.toml", head + '[link]\nlibraries = ["nosuchlib"]\n')
        write(heavy / "src" / "heavy.cone", "mod @c heavy;\n\npub extern fn nosuch() i32;\n")
        write(self.root / "home" / "config.toml",
              f'[registry]\nfolders = ["{packages.as_posix()}"]\n')
        pkg = packages / "light"
        write(pkg / "congo.toml", '[package]\nname = "light"\nversion = "0.1.0"\n'
                                  'output = "library"\nreaches = []\n')
        write(pkg / "src" / "light.cone", "mod light;\n\npub fn one() i32 { 1i32 }\n")
        plain = "mod {0};\n\nimport light;\n\nfn main() i32 {{ light.one() - 1i32 }}\n"
        needs = ("mod {0};\n\nimport light;\nimport heavy;\n\n"
                 "fn main() i32 {{ heavy.nosuch() + light.one() }}\n")
        write(pkg / "tests" / "plain.cone", plain.format("plain"))
        write(pkg / "tests" / "plain.out", "")
        write(pkg / "tests" / "needs.cone", needs.format("needs"))
        write(pkg / "tests" / "needs.out", "")
        write(pkg / "examples" / "show.cone", plain.format("show"))
        write(pkg / "examples" / "demo.cone", needs.format("demo"))
        why = "needs heavy: library nosuchlib is not found"
        run = self.congo("test", cwd=pkg)
        self.assertIn("test plain ... ok", run.stdout)
        self.assertIn(f"test needs ... skipped ({why})", run.stdout)
        self.assertIn(f"example demo ... skipped ({why})", run.stdout)
        self.assertIn(f"light: 2 tests: 1 passed, 0 failed, 1 skipped ({why}); 2 examples: 1"
                      f" built, 0 failed to build, 1 skipped ({why})", run.stdout)
        # A filter that matches only a skipped example still matches
        run = self.congo("test", "demo", cwd=pkg)
        self.assertIn("1 skipped", run.stdout)
        run = self.congo("run", "examples/demo.cone", cwd=pkg, ok=False)
        self.assertIn("link failed", run.stderr)
        # A DLL that is nowhere, of a package that links a library, the same
        if IS_WINDOWS:
            write(heavy / "congo.toml", head + '[link]\nlibraries = ["nosuchlib"]\n'
                                               'runtime = ["nosuchdll"]\n')
            run = self.congo("test", "needs", cwd=pkg)
            self.assertIn("test needs ... skipped (needs heavy: nosuchdll.dll is not found)",
                          run.stdout)
        # reaches is a list of package names
        write(pkg / "congo.toml", '[package]\nname = "light"\nversion = "0.1.0"\n'
                                  'output = "library"\nreaches = "heavy"\n')
        run = self.congo("build", cwd=pkg, ok=False)
        self.assertIn("[package] reaches must be a list of package names", run.stderr)

    @unittest.skipIf(CONGO_EXE, "the Cone Congo has no [native] tables yet")
    def test_a_program_whose_native_library_is_missing_is_skipped(self):
        # A native library the machine lacks skips the programs that need it,
        # though [package] os of the package naming it leaves this system out;
        # a symbol nothing defines is still a failure (row 1740)
        packages = self.root / "cpkgs"
        other = "linux" if congo.HOST_OS != "linux" else "windows"
        head = '[package]\nname = "{}"\nversion = "0.1.0"\noutput = "library"\n'
        write(packages / "wrap" / "congo.toml", head.format("wrap") + f'os = ["{other}"]\n'
              '[native.nat]\nversion = "1.0"\nlicence = "MIT"\npkgconfig = ""\n'
              f'[native.nat.{congo.HOST_OS}]\nlibraries = ["nosuchnative"]\n')
        write(packages / "wrap" / "src" / "wrap.cone", "mod @c wrap;\n\npub extern fn nosuch() i32;\n")
        write(packages / "hole" / "congo.toml", head.format("hole"))
        write(packages / "hole" / "src" / "hole.cone",
              "mod @c hole;\n\npub extern fn nothingDefinesThis() i32;\n")
        write(self.root / "home" / "config.toml",
              f'[registry]\nfolders = ["{packages.as_posix()}"]\n')
        pkg = packages / "user"
        write(pkg / "congo.toml", head.format("user"))
        write(pkg / "src" / "user.cone", "mod user;\n\npub fn one() i32 { 1i32 }\n")
        for name, lib, call in (("needs", "wrap", "nosuch"), ("broken", "hole", "nothingDefinesThis")):
            write(pkg / "tests" / f"{name}.cone",
                  f"mod {name};\n\nimport {lib};\n\nfn main() i32 {{\n  {lib}.{call}()\n}}\n")
            write(pkg / "tests" / f"{name}.out", "")
        run = self.congo("test", cwd=pkg, ok=False)
        self.assertRegex(run.stdout, r"test needs \.\.\. skipped \(needs nat 1\.0: nosuchnative not found")
        self.assertIn("test broken ... FAILED", run.stdout)
        self.assertIn("nothingDefinesThis", run.stdout + run.stderr)
        self.assertIn("user: 2 tests: 0 passed, 1 failed, 1 skipped (needs nat 1.0", run.stdout)

    @unittest.skipIf(CONGO_EXE, "congo.py's own function")
    def test_each_linker_names_a_missing_library(self):
        packages = [congo.Package(name, None, "library", Path("."), Path("."), libraries=libs)
                    for name, libs in (("tls", ["ssl", "crypto"]), ("sdl", ["SDL3"]),
                                       ("sync", ["synchronization"]))]
        for said, found in (
                ("LINK : fatal error LNK1181: cannot open input file 'SDL3.lib'", "sdl"),
                ("LINK : fatal error LNK1104: cannot open file 'sdl3.lib'", "sdl"),
                ("/usr/bin/ld: cannot find -lssl: No such file or directory", "tls"),
                ("/usr/bin/ld.gold: error: cannot find -lSDL3\n", "sdl"),
                ("ld.lld: error: unable to find library -lcrypto", "tls"),
                ("ld: library 'SDL3' not found", "sdl"),
                ("ld: library not found for -lSDL3", "sdl"),
                # not a package's, the system's own, or only the start of a name
                ("cannot open input file 'msvcrt.lib'", None),
                ("cannot open input file 'synchronization.lib'", None),
                ("/usr/bin/ld: cannot find -lssl3: No such file or directory", None),
                ("unresolved external symbol SDL_Init", None)):
            got = congo.missing_library(said, packages)
            self.assertEqual(got and got[0], found, said)

    def test_a_test_that_skips_itself(self):
        # A test that exits with 77 (testing.skip) ran no checks: it is reported
        # as skipped with the last line it printed, nothing is compared or
        # blessed, and the run succeeds. One whose .exit holds 77 is compared
        # as any other, so a test of skip itself still checks its output
        pkg = self.root / "needy"
        write(pkg / "congo.toml",
              '[package]\nname = "needy"\nversion = "0.1.0"\noutput = "library"\n')
        write(pkg / "src" / "needy.cone", "mod needy;\n\npub fn one() i32 { 1i32 }\n")
        test = """
            mod {name};

            import stdio use *;
            import needy;

            fn main() i32 {{
              printStr("{said}\\n");
              {status}i32
            }}
            """
        write(pkg / "tests" / "plain.cone", test.format(name="plain", said="1", status=0))
        write(pkg / "tests" / "plain.out", "1\n")
        write(pkg / "tests" / "needs.cone",
              test.format(name="needs", said="skipped: the data file is absent", status=77))
        run = self.congo("test", "--bless", cwd=pkg)
        self.assertIn("test plain ... ok", run.stdout)
        self.assertIn("test needs ... skipped (the data file is absent)", run.stdout)
        self.assertIn("needy: 2 tests: 1 passed, 0 failed, 1 skipped (the data file is absent);"
                      " 0 examples: 0 built, 0 failed to build", run.stdout)
        for suffix in (".out", ".exit"):
            self.assertFalse((pkg / "tests" / f"needs{suffix}").exists(), suffix)
        # The name filter finds it, and skipping is not a failure
        run = self.congo("test", "needs", cwd=pkg)
        self.assertIn("needy: 1 test: 0 passed, 0 failed, 1 skipped (the data file is absent);",
                      run.stdout)
        # Expected to exit 77, it is compared: a wrong output fails
        write(pkg / "tests" / "needs.exit", "77\n")
        write(pkg / "tests" / "needs.out", "skipped: the data file is absent\n")
        run = self.congo("test", "needs", cwd=pkg)
        self.assertIn("test needs ... ok", run.stdout)
        write(pkg / "tests" / "needs.out", "skipped: something else\n")
        run = self.congo("test", "needs", cwd=pkg, ok=False)
        self.assertIn("test needs ... FAILED", run.stdout)
        self.assertIn("output differs:", run.stdout)

    def test_no_tests_and_a_folder_of_packages(self):
        shelf = self.root / "shelf"
        self.congo("new", "plain", str(shelf / "plain"), "--lib", cwd=self.root)
        # congo new makes tests/ empty; with it gone the package says it has none
        (shelf / "plain" / "tests").rmdir()
        run = self.congo("test", cwd=shelf / "plain")
        self.assertIn("none: plain has no tests folder", run.stdout)
        self.assertIn("plain: 0 tests: 0 passed, 0 failed; 0 examples", run.stdout)
        # At a folder of packages, each package's tests run
        pkg = self.counter(shelf)
        for name in ("wrong", "status"):
            (pkg / "tests" / f"{name}.cone").unlink()
        (pkg / "examples" / "broken.cone").unlink()
        run = self.congo("test", cwd=shelf)
        self.assertIn("Testing counter", run.stdout)
        self.assertIn("Testing plain", run.stdout)
        self.assertIn("2 packages: 1 test: 1 passed, 0 failed; 1 example: 1 built,"
                      " 0 failed to build", run.stdout)


@unittest.skipUnless(IS_WINDOWS, "runtime DLLs are copied on Windows only")
class RuntimeLibraries(unittest.TestCase):
    """[link] runtime: the DLLs a program needs beside it, copied there by
    every build that links an executable, and inherited by whatever imports
    the package that names them."""

    setUp = Scenarios.setUp
    tearDown = Scenarios.tearDown
    congo = Scenarios.congo
    program_output = Scenarios.program_output
    registry = Scenarios.registry

    TRI_HEAD = '[package]\nname = "tri"\nversion = "0.1.0"\noutput = "library"\n'

    def tri(self, packages: Path, runtime: str | None) -> Path:
        """A C package over a real DLL built here, tri3.dll, exporting
        'triple', which multiplies by three, with its import library tri3.lib
        beside it in clib/, which only [link] paths names. The folder is on no
        PATH, so a program runs only if tri3.dll is copied beside it."""
        pkg = packages / "tri"
        write(pkg / "csrc" / "triple.c",
              "__declspec(dllexport) int triple(int n) { return 3 * n; }\n")
        (pkg / "clib").mkdir(parents=True)
        env = congo.Linker.vs_environment()
        found = shutil.which("cl", path=env["PATH"])
        subprocess.run([found, "/nologo", "/LD", "triple.c", "/Fe:../clib/tri3.dll"],
                       cwd=pkg / "csrc", env=env, check=True, capture_output=True)
        self.manifest(pkg, runtime)
        write(pkg / "src" / "tri.cone", "mod @c tri;\n\npub extern fn triple(n: i32) i32;\n")
        return pkg

    def manifest(self, pkg: Path, runtime: str | None) -> None:
        link = '\n[link]\nlibraries = ["tri3"]\npaths = ["clib"]\n'
        write(pkg / "congo.toml", self.TRI_HEAD + link
              + (f"runtime = {runtime}\n" if runtime is not None else ""))

    def app(self) -> Path:
        write(self.root / "app.cone", """
            mod app;

            import stdio;
            import tri;

            fn main() i32 {
              stdio.print <- tri.triple(14i32);
              stdio.print <- "\\n";
              0i32
            }
            """)
        return self.root / "app.cone"

    def test_a_runtime_dll_is_a_hard_link_to_the_store_and_a_change_does_not_write_through(self):
        import hashlib
        store = self.root / "dllstore"
        self.env["CONGO_DLL_STORE"] = str(store)
        if True:
            packages = self.root / "cpkgs"
            self.registry(packages)
            pkg = self.tri(packages, '["tri3"]')
            self.app()
            run = self.congo("run", "app.cone", cwd=self.root)
            self.assertEqual(self.program_output(run), "42\n")
            out = lone_out(self, "app")
            source = pkg / "clib" / "tri3.dll"
            first = hashlib.sha256(source.read_bytes()).hexdigest()
            stored = store / first / "tri3.dll"
            self.assertTrue(stored.is_file())
            self.assertEqual(os.stat(out / "tri3.dll").st_ino, os.stat(stored).st_ino)
            # Another worktree's link to the same store copy
            other = self.root / "other-tri3.dll"
            os.link(stored, other)
            # The DLL changes: this build replaces its file; the other link and
            # the store keep the old bytes
            source.write_bytes(source.read_bytes() + b"\0")
            run = self.congo("run", "app.cone", cwd=self.root)
            self.assertEqual(self.program_output(run), "42\n")
            self.assertEqual((out / "tri3.dll").read_bytes(), source.read_bytes())
            self.assertEqual(hashlib.sha256(other.read_bytes()).hexdigest(), first)
            self.assertEqual(hashlib.sha256(stored.read_bytes()).hexdigest(), first)

    def test_a_runtime_dll_is_copied_beside_the_program(self):
        packages = self.root / "cpkgs"
        self.registry(packages)
        pkg = self.tri(packages, None)
        self.app()
        # Without runtime the program links, against tri3.lib, but cannot start:
        # Windows finds no tri3.dll beside it or on PATH
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertNotEqual(run.returncode, 0)
        out = lone_out(self, "app")
        # ... and says so, by the program's full path, the loader's dialog
        # suppressed (ErrorMode)
        self.assertIn(f"{(out / 'app.exe').resolve()} could not start: a DLL it needs was"
                      f" not found (0xC0000135)", run.stderr)
        self.assertTrue((out / "app.exe").is_file())
        self.assertFalse((out / "tri3.dll").exists())

        # Named in [link] runtime, it is copied beside the program, which runs:
        # 3 * 14 = 42
        self.manifest(pkg, '["tri3"]')
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "42\n")
        source = pkg / "clib" / "tri3.dll"
        copying = f"Copying {source.relative_to(self.root)}\n"
        self.assertIn(copying, run.stdout)
        self.assertEqual((out / "tri3.dll").read_bytes(), source.read_bytes())

        # Copied again only when it has changed: the copy there is left alone
        os.utime(out / "tri3.dll", (1_000_000_000, 1_000_000_000))
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "42\n")
        self.assertNotIn("Copying", run.stdout)
        self.assertEqual((out / "tri3.dll").stat().st_mtime, 1_000_000_000)
        # A byte added past the end of the DLL, where Windows' loader does not
        # look, changes the file: it is copied again
        source.write_bytes(source.read_bytes() + b"\0")
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "42\n")
        self.assertIn(copying, run.stdout)
        self.assertEqual((out / "tri3.dll").read_bytes(), source.read_bytes())

        # One that is nowhere is an error naming it and the package that asked,
        # and the program is not linked: the one an earlier build left is gone
        self.manifest(pkg, '["tri3", "nosuch"]')
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertEqual(run.returncode, 1)
        self.assertIn("congo: error: tri's [link] runtime names nosuch, but nosuch.dll is in"
                      " none of the folders Congo looks in: [link] paths (", run.stderr)
        self.assertIn(str(pkg / "clib"), run.stderr)
        self.assertIn("then the folders LIB lists, then the folders PATH lists", run.stderr)
        self.assertFalse((out / "app.exe").exists())

        # The list holds bare names, and is a list of strings
        self.manifest(pkg, '["tri3.dll"]')
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertIn("[link] runtime \"tri3.dll\" must be the DLL's bare name", run.stderr)
        self.manifest(pkg, '"tri3"')
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertIn("[link] runtime must be a list of strings", run.stderr)
        write(pkg / "congo.toml", self.TRI_HEAD + '\n[link]\nruntimes = ["tri3"]\n')
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertIn("'runtimes' is not a [link] key; the keys are libraries, paths and"
                      " runtime", run.stderr)

    def test_a_runtime_dll_may_be_named_by_the_windows_section(self):
        # [link.windows] holds the same keys as [link]: its library, folder and
        # DLL are added to the plain table's (here, none), and a mistake in
        # its runtime list is named by the section
        packages = self.root / "cpkgs"
        self.registry(packages)
        pkg = self.tri(packages, None)
        self.app()
        write(pkg / "congo.toml", self.TRI_HEAD + '\n[link.windows]\nlibraries = ["tri3"]\n'
              'paths = ["clib"]\nruntime = ["tri3"]\n\n[link.linux]\nruntime = ["nosuch"]\n')
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "42\n")
        out = lone_out(self, "app")
        source = pkg / "clib" / "tri3.dll"
        self.assertEqual((out / "tri3.dll").read_bytes(), source.read_bytes())
        # A DLL that is nowhere is named with the package, whichever table
        # held it
        write(pkg / "congo.toml", self.TRI_HEAD + '\n[link]\nruntime = ["tri3"]\n'
              '\n[link.windows]\nlibraries = ["tri3"]\npaths = ["clib"]\nruntime = ["nosuch"]\n')
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertIn("congo: error: tri's [link] runtime names nosuch, but nosuch.dll is in"
                      " none of the folders Congo looks in: [link] paths (", run.stderr)
        write(pkg / "congo.toml", self.TRI_HEAD + '\n[link.windows]\nruntime = ["tri3.dll"]\n')
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertIn("[link.windows] runtime \"tri3.dll\" must be the DLL's bare name",
                      run.stderr)

    def test_a_test_missing_its_dll_names_the_program(self):
        # 'congo test' runs the program as a debuggee; with no dialog, the
        # failure says which program could not start
        packages = self.root / "cpkgs"
        self.registry(packages)
        self.tri(packages, None)
        user = self.root / "user"
        write(user / "congo.toml",
              '[package]\nname = "user"\nversion = "0.1.0"\noutput = "library"\n')
        write(user / "src" / "user.cone", "mod user;\n\nimport tri;\n")
        write(user / "tests" / "triple.cone", """
            mod triple;

            import stdio;
            import tri;

            fn main() i32 {
              stdio.print <- tri.triple(14i32);
              0i32
            }
            """)
        write(user / "tests" / "triple.out", "42")
        run = self.congo("test", cwd=user, ok=False)
        exe = (user / "build" / "debug" / "tests" / "triple" / "triple.exe").resolve()
        self.assertIn(f"{exe} could not start: a DLL it needs was not found (0xC0000135)",
                      run.stdout + run.stderr)

    def test_an_importer_inherits_the_list(self):
        # A program importing a library that imports tri names nothing of
        # tri's, and still gets tri3.dll beside it, for build and run alike
        packages = self.root / "cpkgs"
        self.registry(packages)
        self.tri(packages, '["tri3"]')
        write(packages / "wrap" / "congo.toml",
              '[package]\nname = "wrap"\nversion = "0.1.0"\noutput = "library"\n')
        write(packages / "wrap" / "src" / "wrap.cone", """
            mod wrap;

            import tri;

            pub fn sextuple(n: i32) i32 {
              2i32 * tri.triple(n)
            }
            """)
        self.congo("new", "user", cwd=self.root)
        user = self.root / "user"
        write(user / "src" / "user.cone", """
            mod user;

            import stdio;
            import wrap;

            fn main() i32 {
              stdio.print <- wrap.sextuple(7i32);
              stdio.print <- "\\n";
              0i32
            }
            """)
        self.congo("build", cwd=user)
        self.assertTrue((user / "build" / "debug" / "tri3.dll").is_file())
        # 2 * 3 * 7 = 42
        run = self.congo("run", cwd=user)
        self.assertEqual(self.program_output(run), "42\n")

    def test_where_a_runtime_dll_is_looked_for(self):
        # [link] paths first, then each folder of the fetched-dependencies
        # folder (CONE_DEPS here), then LIB's folders, then PATH's. Each place
        # holds a different file named fake.dll, which the program never loads
        packages = self.root / "cpkgs"
        self.registry(packages)
        pkg = packages / "fake"
        write(pkg / "congo.toml",
              '[package]\nname = "fake"\nversion = "0.1.0"\noutput = "library"\n'
              '\n[link]\npaths = ["clib"]\nruntime = ["fake"]\n')
        write(pkg / "src" / "fake.cone", "mod fake;\n\npub fn one() i32 {\n  1i32\n}\n")
        write(self.root / "app.cone", """
            mod app;

            import fake;

            fn main() i32 {
              fake.one() - 1i32
            }
            """)
        deps = self.root / "deps"
        places = {"paths": pkg / "clib", "deps": deps / "b", "lib": self.root / "libdir",
                  "path": self.root / "pathdir"}
        (deps / "a").mkdir(parents=True)        # searched first, but holds no fake.dll
        for name, folder in places.items():
            folder.mkdir(parents=True, exist_ok=True)
            (folder / "fake.dll").write_bytes(name.encode())
        self.env["CONE_DEPS"] = str(deps)
        self.env["LIB"] = f"{places['lib']};{self.env.get('LIB', '')}"
        self.env["PATH"] = f"{places['path']};{self.env['PATH']}"
        for name in ("paths", "deps", "lib", "path"):
            self.congo("run", "app.cone", cwd=self.root)
            copied = lone_out(self, "app") / "fake.dll"
            self.assertEqual(copied.read_bytes(), name.encode(), name)
            (places[name] / "fake.dll").unlink()
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertIn("fake's [link] runtime names fake, but fake.dll is in none", run.stderr)
        self.assertIn(f"then each folder in {deps} (python tools/deps/fetch.py fills it)",
                      run.stderr)

    def test_congo_test_copies_beside_each_test_and_example(self):
        # Each test and example is linked into a folder of its own, and the DLL
        # goes beside each; the test passes only if tri3.dll loads
        pkg = self.tri(self.root, '["tri3"]')
        program = """
            mod {name};

            import stdio;
            import tri;

            fn main() i32 {{
              stdio.print <- tri.triple(5i32);
              stdio.print <- "\\n";
              0i32
            }}
            """
        write(pkg / "tests" / "triples.cone", program.format(name="triples"))
        write(pkg / "tests" / "triples.out", "15\n")
        write(pkg / "examples" / "show.cone", program.format(name="show"))
        run = self.congo("test", cwd=pkg)
        self.assertIn("test triples ... ok", run.stdout)
        self.assertIn("example show ... built", run.stdout)
        source = (pkg / "clib" / "tri3.dll").read_bytes()
        build = pkg / "build" / "debug"
        for folder in (build / "tests" / "triples", build / "examples" / "show"):
            self.assertEqual((folder / "tri3.dll").read_bytes(), source, folder)
        # The test runs print no Copying line
        self.assertNotIn("Copying", run.stdout)


class NativeLibraries(unittest.TestCase):
    """[native.<name>]: a package's native libraries by name and version, the
    system's copy first, else a pinned, hash-verified download kept in a cache
    (row 1651). Probes of the system are patched; the downloads are file:// URLs."""

    HEAD = '[package]\nname = "nat"\nversion = "0.1.0"\noutput = "library"\n'
    OPENSSL = textwrap.dedent('''
        [native.openssl]
        version = "3.0"
        licence = "Apache-2.0"
        install = "apt install libssl-dev"
        [native.openssl.linux]
        libraries = ["ssl", "crypto"]
        [native.openssl.windows]
        libraries = ["libssl", "libcrypto"]
        runtime = ["libssl-3", "libcrypto-3"]
        ''')

    def setUp(self):
        import unittest.mock
        self.mock = unittest.mock
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.cache = self.root / "cache"
        patcher = self.mock.patch.dict(os.environ, {"CONGO_NATIVE_CACHE": str(self.cache)})
        patcher.start()
        self.addCleanup(patcher.stop)

    def natives(self, text: str, system: str = "linux") -> list:
        import tomllib
        path = self.root / "congo.toml"
        write(path, self.HEAD + text)
        return congo.read_natives(path, tomllib.loads(path.read_text(encoding="utf-8"))["native"],
                                  system)

    def serve(self, files: dict[str, bytes]) -> tuple[str, dict[str, str]]:
        """A folder of files as a file:// URL (ending in /), and each file's SHA-256."""
        folder = self.root / "served"
        for name, data in files.items():
            (folder / name).parent.mkdir(parents=True, exist_ok=True)
            (folder / name).write_bytes(data)
        return folder.as_uri() + "/", {n: hashlib.sha256(d).hexdigest() for n, d in files.items()}

    def fetched(self, url: str, hashes: dict[str, str], extra: str = "", version: str = "1.2.3",
                system: str = "linux") -> str:
        files = "".join(f'  "{h}  {n}",\n' for n, h in hashes.items())
        return (f'\n[native.tri]\nversion = "1.0"\nlicence = "MIT"\n'
                f'[native.tri.{system}]\nlibraries = ["tri"]\n'
                f'[native.tri.{system}.fetch]\nurl = "{url}"\nversion = "{version}"\n{extra}\n'
                f'files = [\n{files}]\n')

    def test_the_manifest_is_read_for_one_system(self):
        [ssl] = self.natives(self.OPENSSL, "linux")
        self.assertEqual((ssl.name, ssl.version, ssl.licence), ("openssl", "3.0", "Apache-2.0"))
        self.assertEqual((ssl.libraries, ssl.runtime), (["ssl", "crypto"], []))
        self.assertEqual((ssl.pkgconfig, ssl.install, ssl.fetch),
                         ("openssl", "apt install libssl-dev", None))
        [win] = self.natives(self.OPENSSL, "windows")
        self.assertEqual((win.libraries, win.runtime),
                         (["libssl", "libcrypto"], ["libssl-3", "libcrypto-3"]))
        [mac] = self.natives(self.OPENSSL, "macos")
        self.assertEqual((mac.libraries, mac.runtime), ([], []))
        # The plain table applies on every system, and a section adds to it
        [one] = self.natives('\n[native.z]\nversion = "1"\nlicence = "X"\nlibraries = ["a"]\n'
                             'pkgconfig = ""\n[native.z.linux]\nlibraries = ["b"]\n', "linux")
        self.assertEqual((one.libraries, one.pkgconfig), (["a", "b"], ""))

    def test_every_native_library_of_the_library_is_named_on_linux(self):
        # The nightly builds on Linux the programs of packages that import one
        # whose [package] os leaves Linux out (sdl). With no library named there
        # nothing is linked and every symbol is undefined: a failure, where a
        # named library is linked, or is missing and its programs are skipped
        import tomllib
        unnamed = []
        for path in sorted(congo.REPO_PACKAGES.glob(f"*/{congo.MANIFEST}")):
            table = tomllib.loads(path.read_text(encoding="utf-8")).get("native", {})
            unnamed += [f"{path.parent.name}: [native.{n.name}]"
                        for n in congo.read_natives(path, table, "linux") if not n.libraries]
        self.assertEqual(unnamed, [])

    def test_a_native_table_that_is_wrong_is_refused_whatever_the_system(self):
        good = '\n[native.z]\nversion = "1.0"\nlicence = "MIT"\n'
        bad = {
            "licence": ('\n[native.z]\nversion = "1.0"\n', "licence"),
            "version": ('\n[native.z]\nlicence = "MIT"\n', "version"),
            "key": (good + 'speed = 3\n', "speed"),
            "system": (good + '[native.z.beos]\nlibraries = ["a"]\n', "beos"),
            "suffix": (good + '[native.z.linux]\nlibraries = ["a.so"]\n', "bare name"),
            "older": (good + '[native.z.windows.fetch]\nurl = "file:///x/"\nversion = "0.9"\n'
                      'files = ["' + "0" * 64 + '  a.dll"]\n', "older"),
            "files": (good + '[native.z.windows.fetch]\nurl = "file:///x/"\nversion = "1.0"\n'
                      'files = ["abc a.dll"]\n', "64 lower case hex digits"),
            "hash": (good + '[native.z.windows.fetch]\nurl = "file:///x/"\nversion = "1.0"\n'
                     'sha256 = "abc"\n', "SHA-256"),
            "nohash": (good + '[native.z.windows.fetch]\nurl = "file:///x/"\nversion = "1.0"\n',
                       "sha256"),
        }
        for label, (text, said) in bad.items():
            with self.subTest(label):
                with self.assertRaisesRegex(congo.CongoError, said):
                    self.natives(text, "linux")

    def test_versions_are_compared_by_their_numbers(self):
        at_least = congo.version_at_least
        self.assertTrue(at_least("3.0.13", "3.0"))
        self.assertTrue(at_least("3.5.9", "3.5"))
        self.assertTrue(at_least("3.10", "3.9"))
        self.assertTrue(at_least("1.1.1w", "1.1.1"))
        self.assertFalse(at_least("3.0.13", "3.5"))
        self.assertFalse(at_least("1.1.1", "3.0"))
        self.assertTrue(at_least("23", "23.0"))

    def test_the_system_copy_is_used_and_reported_with_its_version(self):
        [ssl] = self.natives(self.OPENSSL)
        with self.mock.patch.object(congo, "pkgconfig_probe",
                                    return_value=("3.0.13", [Path("/usr/lib/x86_64-linux-gnu")])):
            got = congo.resolve_native(ssl, "linux")
        self.assertEqual((got.source, got.version), ("system", "3.0.13"))
        self.assertEqual(got.libraries, ["ssl", "crypto"])
        self.assertEqual(got.report_line(), "openssl\t3.0.13\tsystem pkg-config openssl\tApache-2.0")

    def test_without_pkg_config_the_linkers_search_finds_it_with_no_version(self):
        [ssl] = self.natives(self.OPENSSL)
        found = lambda lib, folders, system: Path(f"/usr/lib/lib{lib}.so")
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=None), \
                self.mock.patch.object(congo, "linker_search", side_effect=found):
            got = congo.resolve_native(ssl, "linux")
        self.assertEqual((got.source, got.version), ("system", "unknown"))
        self.assertEqual(got.report_line(), f"openssl\tunknown\tsystem {Path('/usr/lib/libssl.so')}\tApache-2.0")

    def test_a_system_copy_too_old_or_missing_is_refused_with_what_to_install(self):
        [ssl] = self.natives(self.OPENSSL)
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=("1.1.1", [])):
            with self.assertRaises(congo.MissingLibrary) as old:
                congo.resolve_native(ssl, "linux")
        said = str(old.exception)
        for text in ("openssl", "3.0", "1.1.1", "apt install libssl-dev", "names no download"):
            self.assertIn(text, said)
        self.assertTrue(old.exception.needs.startswith("needs openssl"))
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=None), \
                self.mock.patch.object(congo, "linker_search", return_value=None):
            with self.assertRaises(congo.MissingLibrary) as gone:
                congo.resolve_native(ssl, "linux")
        self.assertIn("not found", str(gone.exception))
        self.assertIn("3.0", str(gone.exception))

    def test_a_windows_library_with_no_download_is_searched_in_paths_and_lib(self):
        write(self.root / "lib" / "tri.lib", "x")
        text = '\n[native.tri]\nversion = "1"\nlicence = "MIT"\n[native.tri.windows]\n' \
               'libraries = ["tri"]\npaths = ["lib"]\n'
        [tri] = self.natives(text, "windows")
        got = congo.resolve_native(tri, "windows")
        self.assertEqual(got.source, "system")
        self.assertEqual(got.paths, [(self.root / "lib").resolve()])
        self.assertEqual(got.report_line().split("\t")[:2], ["tri", "unknown"])
        [tri] = self.natives(text.replace('paths = ["lib"]', 'paths = ["nowhere"]'), "windows")
        with self.mock.patch.dict(os.environ, {"LIB": ""}):
            with self.assertRaises(congo.MissingLibrary) as gone:
                congo.resolve_native(tri, "windows")
        self.assertIn("LIB", str(gone.exception))
        with self.mock.patch.dict(os.environ, {"LIB": str(self.root / "lib")}):
            self.assertEqual(congo.resolve_native(tri, "windows").source, "system")

    def test_a_download_from_a_file_url_is_checked_and_cached(self):
        url, hashes = self.serve({"libtri.so": b"tri-bytes", "LICENSE": b"MIT"})
        [tri] = self.natives(self.fetched(url, hashes))
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=None), \
                self.mock.patch.object(congo, "linker_search", return_value=None):
            got = congo.resolve_native(tri, "linux")
        self.assertEqual((got.source, got.version), ("fetch", "1.2.3"))
        self.assertEqual(got.paths[0].parent, self.cache / "tri")
        self.assertTrue(got.paths[0].name.startswith("1.2.3-"))
        self.assertEqual((got.paths[0] / "libtri.so").read_bytes(), b"tri-bytes")
        line = got.report_line().split("\t")
        self.assertEqual(line[:2], ["tri", "1.2.3"])
        self.assertTrue(line[2].startswith(f"fetch {url} sha256:"))
        self.assertEqual(line[3], "MIT")

    def test_a_system_copy_too_old_gives_way_to_the_download(self):
        url, hashes = self.serve({"libtri.so": b"tri-bytes"})
        [tri] = self.natives(self.fetched(url, hashes))
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=("0.5", [])):
            got = congo.resolve_native(tri, "linux")
        self.assertEqual((got.source, got.version), ("fetch", "1.2.3"))

    def test_an_archive_is_extracted_once_and_nothing_escapes_it(self):
        import zipfile
        archive = self.root / "served" / "tri-1.2.3.zip"
        archive.parent.mkdir(parents=True)
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr("tri-1.2.3/lib/libtri.a", "archive")
            z.writestr("tri-1.2.3/bin/tri.dll", "dll")
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        text = (f'\n[native.tri]\nversion = "1.0"\nlicence = "MIT"\n[native.tri.linux]\n'
                f'libraries = ["tri"]\n[native.tri.linux.fetch]\nurl = "{archive.as_uri()}"\n'
                f'version = "1.2.3"\nsha256 = "{digest}"\nroot = "tri-1.2.3"\npaths = ["lib", "bin"]\n')
        [tri] = self.natives(text)
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=None), \
                self.mock.patch.object(congo, "linker_search", return_value=None):
            got = congo.resolve_native(tri, "linux")
        self.assertEqual([p.name for p in got.paths], ["lib", "bin"])
        self.assertEqual((got.paths[0] / "libtri.a").read_text(), "archive")
        # An archive that names a file outside its own folder is refused
        evil = self.root / "served" / "evil.zip"
        with zipfile.ZipFile(evil, "w") as z:
            z.writestr("../escaped.txt", "no")
        text = text.replace(archive.as_uri(), evil.as_uri()).replace(
            digest, hashlib.sha256(evil.read_bytes()).hexdigest()).replace('"1.2.3"', '"1.2.4"')
        [bad] = self.natives(text)
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=None), \
                self.mock.patch.object(congo, "linker_search", return_value=None):
            with self.assertRaisesRegex(congo.CongoError, "outside"):
                congo.resolve_native(bad, "linux")
        self.assertFalse((self.cache / "tri" / "escaped.txt").exists())
        self.assertFalse(list(self.cache.rglob("escaped.txt")))

    def test_a_conda_package_is_unpacked_to_its_files(self):
        # conda-forge's .conda: a zip holding pkg-*.tar.zst (the files) and info-*.tar.zst
        import io
        import tarfile
        import zipfile
        if not (shutil.which("zstd") or sys.version_info >= (3, 14)):
            self.skipTest("unpacking a .conda needs the zstd program or Python 3.14")
        tar_bytes = io.BytesIO()
        with tarfile.open(fileobj=tar_bytes, mode="w") as t:
            for name, data in (("lib/libtri.so.3", b"tri-bytes"), ("include/tri.h", b"h")):
                info = tarfile.TarInfo(name)
                info.size = len(data)
                t.addfile(info, io.BytesIO(data))
            link = tarfile.TarInfo("lib/libtri.so")
            link.type, link.linkname = tarfile.SYMTYPE, "libtri.so.3"
            t.addfile(link)
        plain = self.root / "pkg.tar"
        plain.write_bytes(tar_bytes.getvalue())
        if shutil.which("zstd"):
            subprocess.run([shutil.which("zstd"), "-q", "-f", str(plain), "-o", f"{plain}.zst"],
                           check=True)
        else:
            from compression import zstd
            Path(f"{plain}.zst").write_bytes(zstd.compress(plain.read_bytes()))
        archive = self.root / "served" / "tri-1.2.3-h0_0.conda"
        archive.parent.mkdir(parents=True)
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr("metadata.json", "{}")
            z.write(f"{plain}.zst", "pkg-tri-1.2.3-h0_0.tar.zst")
            z.writestr("info-tri-1.2.3-h0_0.tar.zst", "not unpacked")
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        text = (f'\n[native.tri]\nversion = "1.0"\nlicence = "MIT"\n[native.tri.linux]\n'
                f'libraries = ["tri"]\n[native.tri.linux.fetch]\nurl = "{archive.as_uri()}"\n'
                f'version = "1.2.3"\nsha256 = "{digest}"\npaths = ["lib"]\n')
        [tri] = self.natives(text)
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=None), \
                self.mock.patch.object(congo, "linker_search", return_value=None):
            got = congo.resolve_native(tri, "linux")
        self.assertEqual((got.paths[0] / "libtri.so.3").read_bytes(), b"tri-bytes")
        self.assertEqual(sorted(p.name for p in got.paths[0].parent.iterdir() if p.name != ".complete"),
                         ["include", "lib"])

    def test_a_conda_package_with_no_files_inside_is_refused(self):
        import zipfile
        archive = self.root / "served" / "empty.conda"
        archive.parent.mkdir(parents=True)
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr("metadata.json", "{}")
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        text = (f'\n[native.tri]\nversion = "1.0"\nlicence = "MIT"\n[native.tri.linux]\n'
                f'libraries = ["tri"]\n[native.tri.linux.fetch]\nurl = "{archive.as_uri()}"\n'
                f'version = "1.2.3"\nsha256 = "{digest}"\n')
        [tri] = self.natives(text)
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=None), \
                self.mock.patch.object(congo, "linker_search", return_value=None):
            with self.assertRaisesRegex(congo.CongoError, r"holds one pkg-\*\.tar\.zst"):
                congo.resolve_native(tri, "linux")

    def test_a_download_with_the_wrong_hash_is_refused_and_nothing_is_kept(self):
        url, hashes = self.serve({"libtri.so": b"tri-bytes"})
        [tri] = self.natives(self.fetched(url, {"libtri.so": "0" * 64}))
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=None), \
                self.mock.patch.object(congo, "linker_search", return_value=None):
            with self.assertRaises(congo.CongoError) as bad:
                congo.resolve_native(tri, "linux")
        self.assertNotIsInstance(bad.exception, congo.MissingLibrary)
        self.assertIn(hashes["libtri.so"], str(bad.exception))
        self.assertEqual([p for p in self.cache.rglob("*") if p.is_file()], [])

    def test_the_cached_copy_serves_a_build_with_no_network_and_is_checked_each_time(self):
        url, hashes = self.serve({"libtri.so": b"tri-bytes"})
        [tri] = self.natives(self.fetched(url, hashes))
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=None), \
                self.mock.patch.object(congo, "linker_search", return_value=None):
            first = congo.resolve_native(tri, "linux")
            shutil.rmtree(self.root / "served")
            again = congo.resolve_native(tri, "linux")
            self.assertEqual(again.paths, first.paths)
            # A cached file that changed is not used; with no network to replace it, the build stops
            (first.paths[0] / "libtri.so").write_bytes(b"tampered")
            with self.assertRaises(congo.MissingLibrary):
                congo.resolve_native(tri, "linux")
            self.assertFalse((first.paths[0] / "libtri.so").is_file())
            # With the network back, the copy is made good
            self.serve({"libtri.so": b"tri-bytes"})
            self.assertEqual(congo.resolve_native(tri, "linux").paths, first.paths)
            self.assertEqual((first.paths[0] / "libtri.so").read_bytes(), b"tri-bytes")

    def test_no_network_and_no_cached_copy_says_what_to_download_from_where(self):
        url = (self.root / "nowhere").as_uri() + "/"
        digest = "ab" * 32
        [tri] = self.natives(self.fetched(url, {"libtri.so": digest}))
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=None), \
                self.mock.patch.object(congo, "linker_search", return_value=None):
            with self.assertRaises(congo.MissingLibrary) as gone:
                congo.resolve_native(tri, "linux")
        said = str(gone.exception)
        for text in (url + "libtri.so", digest, str(self.cache), "tri", "1.2.3"):
            self.assertIn(text, said)
        self.assertTrue(gone.exception.needs.startswith("needs tri"))
        # The skip line says why the download failed, on one line
        with self.mock.patch.object(congo, "pkgconfig_probe", return_value=None), \
                self.mock.patch.object(congo, "linker_search", return_value=None), \
                self.mock.patch.object(congo.urllib.request, "urlopen",
                                       side_effect=OSError("name not\nresolved")):
            with self.assertRaises(congo.MissingLibrary) as offline:
                congo.resolve_native(tri, "linux")
        self.assertTrue(offline.exception.needs.startswith("needs tri"))
        self.assertIn("the download failed (name not resolved)", offline.exception.needs)

    @unittest.skipUnless(sys.platform == "win32", "Authenticode signatures are Windows'")
    def test_an_unsigned_dll_is_refused_where_a_signer_is_named(self):
        url, hashes = self.serve({"tri.dll": b"not a signed dll"})
        [tri] = self.natives(self.fetched(url, hashes, 'signer = "Somebody"\n', system="windows"),
                             "windows")
        with self.assertRaisesRegex(congo.CongoError, "signature"):
            congo.resolve_native(tri, "windows")
        self.assertEqual([p for p in self.cache.rglob("*.dll")], [])


@unittest.skipIf(CONGO_EXE, "the Cone Congo has no [native] tables or 'native' command yet (row 1651 is congo.py's; the port waits on row 1460)")
class NativeBuilds(unittest.TestCase):
    """A package that declares a native library, built and reported by Congo
    itself: the library is built here, served as a file:// folder, fetched,
    linked, and listed in build/native.txt and by 'congo native'."""

    tearDown = Scenarios.tearDown
    congo = Scenarios.congo
    program_output = Scenarios.program_output
    registry = Scenarios.registry

    def setUp(self):
        Scenarios.setUp(self)
        self.cache = self.root / "cache"
        self.env["CONGO_NATIVE_CACHE"] = str(self.cache)

    def library(self) -> dict[str, bytes]:
        """tri3: 'triple', which multiplies by three, as a DLL and its import
        library on Windows, a shared object elsewhere."""
        work = self.root / "csrc"
        write(work / "triple.c", "#ifdef _WIN32\n__declspec(dllexport)\n#endif\n"
                                 "int triple(int n) { return 3 * n; }\n")
        if sys.platform == "win32":
            env = congo.Linker.vs_environment()
            found = shutil.which("cl", path=env["PATH"])
            _real_subprocess.run([found, "/nologo", "/LD", "triple.c", "/Fe:tri3.dll"], cwd=work,
                                 env=env, check=True, capture_output=True)
            return {"tri3.dll": (work / "tri3.dll").read_bytes(),
                    "tri3.lib": (work / "tri3.lib").read_bytes()}
        _real_subprocess.run(["cc", "-shared", "-fPIC", "triple.c", "-o", "libtri3.so"], cwd=work,
                             check=True, capture_output=True)
        return {"libtri3.so": (work / "libtri3.so").read_bytes()}

    def package(self, packages: Path, url: str, hashes: dict[str, str]) -> None:
        files = "".join(f'"{h}  {n}", ' for n, h in hashes.items())
        runtime ='runtime = ["tri3"]\n' if sys.platform == "win32" else ""
        write(packages / "tri" / "congo.toml", f"""
            [package]
            name = "tri"
            version = "0.1.0"
            output = "library"

            [native.tri3]
            version = "1.0"
            licence = "MIT"
            pkgconfig = ""
            [native.tri3.{congo.HOST_OS}]
            libraries = ["tri3"]
            {runtime}
            [native.tri3.{congo.HOST_OS}.fetch]
            url = "{url}"
            version = "1.0.0"
            files = [{files}]
            """)
        write(packages / "tri" / "src" / "tri.cone", "mod @c tri;\n\npub extern fn triple(n: i32) i32;\n")
        write(self.root / "app.cone", """
            mod app;

            import stdio;
            import tri;

            fn main() i32 {
              stdio.print <- tri.triple(14i32);
              stdio.print <- "\\n";
              0i32
            }
            """)

    def test_a_fetched_library_links_is_reported_and_serves_a_build_with_no_network(self):
        files = self.library()
        served = self.root / "served"
        for name, data in files.items():
            (served / name).parent.mkdir(parents=True, exist_ok=True)
            (served / name).write_bytes(data)
        url = served.as_uri() + "/"
        hashes = {n: hashlib.sha256(d).hexdigest() for n, d in files.items()}
        packages = self.root / "cpkgs"
        self.registry(packages)
        self.package(packages, url, hashes)
        # 'congo native' fetches and reports, and builds nothing
        listed = self.congo("native", "app.cone", cwd=self.root)
        [line] = listed.stdout.splitlines()
        # Linux finds a fetched shared library by LD_LIBRARY_PATH, macOS by DYLD_LIBRARY_PATH: a program's own business
        [folder] = (self.cache / "tri3").glob("1.0.0-*")
        self.env["DYLD_LIBRARY_PATH" if sys.platform == "darwin" else "LD_LIBRARY_PATH"] = str(folder)
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "42\n")
        report = next((self.root / "home" / "lone").glob("app-*")) / compiler_folder(self.env) / "debug" / ".." / "native.txt"
        self.assertTrue(report.is_file(), f"no {report}")
        self.assertEqual(report.read_text(encoding="utf-8").splitlines(), [line])
        fields = line.split("\t")
        self.assertEqual(fields[:2], ["tri3", "1.0.0"])
        self.assertTrue(fields[2].startswith(f"fetch {url} sha256:"), line)
        self.assertEqual(fields[3], "MIT")
        # The source gone, a build still works from the cache
        shutil.rmtree(served)
        if sys.platform == "win32":
            run = self.congo("run", "app.cone", cwd=self.root)
            self.assertEqual(self.program_output(run), "42\n")
        self.assertEqual(self.congo("native", "app.cone", cwd=self.root).stdout.splitlines(), [line])
        # The cache gone as well: it fails, saying what to download from where
        shutil.rmtree(self.cache)
        again = self.congo("native", "app.cone", cwd=self.root, ok=False)
        self.assertNotEqual(again.returncode, 0)
        self.assertIn(url, again.stderr)
        self.assertIn(str(self.cache), again.stderr)

    def test_a_program_with_no_native_library_has_none_to_report(self):
        write(self.root / "plain.cone", "mod plain;\n\nfn main() i32 {\n  0i32\n}\n")
        self.assertEqual(self.congo("native", "plain.cone", cwd=self.root).stdout, "")


def entry_points(spv: Path) -> list[str]:
    """The names of a SPIR-V module's GLCompute entry points: each OpEntryPoint
    (opcode 15) whose execution model is GLCompute (5), its name the literal
    string after the entry's id, four bytes a word, ending in a zero."""
    data = spv.read_bytes()
    words = [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data), 4)]
    assert words[0] == 0x07230203, "SPIR-V's magic number"
    names, at = [], 5
    while at < len(words):
        count, op = words[at] >> 16, words[at] & 0xFFFF
        if op == 15 and words[at + 1] == 5:
            raw = b"".join(w.to_bytes(4, "little") for w in words[at + 3:at + count])
            names.append(raw.split(b"\0")[0].decode())
        at += max(count, 1)
    return names


class GpuKernels(unittest.TestCase):
    """[package] targets = ["native", "gpu"]: a marked package's kernels
    compiled for the GPU into <name>.spv, with what it imports from their
    source, and copied beside every program that imports it; an import not
    marked refused, naming the chain that pulled it in [Jon 3 Oct 2026]."""

    setUp = Scenarios.setUp
    tearDown = Scenarios.tearDown
    congo = Scenarios.congo
    program_output = Scenarios.program_output
    registry = Scenarios.registry

    KERN = """
        mod kern;

        import geomath use *;

        pub fn half(x: f32) f32 {
          x * 0.5
        }

        // A kernel: one invocation for each point
        pub fn @compute(64) scale(inv: Invocation, points: &Array[Vec3], out: &mut Array[f32]) {
          let i = usize.from(inv.globalId[0usize]);
          if i < out.len && i < points.len {
            out[i] = half(points[i].length());
          }
        }
        """

    PROGRAM = """
        mod {name};

        import stdio;
        import fs;
        import kern;

        fn main() i32 {{
          if kern.half(8.) == 4. {{
            stdio.print <- "half of 8 is 4\\n";
          }}
          if fs.isFile("kern.spv") {{
            stdio.print <- "kern.spv is here\\n";
          }}
          0i32
        }}
        """

    def package(self, folder: Path, name: str, source: str, gpu: bool = True,
                output: str = "library") -> Path:
        targets = 'targets = ["native", "gpu"]\n' if gpu else ""
        write(folder / "congo.toml", f'[package]\nname = "{name}"\nversion = "0.1.0"\n'
                                     f'output = "{output}"\n{targets}')
        write(folder / "src" / f"{name}.cone", source)
        return folder

    def test_targets_are_checked(self):
        pkg = self.package(self.root / "lib1", "lib1", "mod lib1;\n", gpu=False)
        head = '[package]\nname = "lib1"\nversion = "0.1.0"\noutput = "library"\n'
        for targets, said in (
                ('"gpu"', '[package] targets must be a list of targets, such as'
                          ' ["native", "gpu"]'),
                ('["native", "cuda"]', '[package] targets names "cuda", which is not a target;'
                                       ' the targets are "native" and "gpu"'),
                ('["gpu"]', '[package] targets must name "native": a package built for the'
                            ' GPU alone is not built yet'),
                ('[]', '[package] targets must name "native"')):
            write(pkg / "congo.toml", head + f"targets = {targets}\n")
            run = self.congo("build", cwd=pkg, ok=False)
            self.assertIn(said, run.stderr, targets)
        write(pkg / "congo.toml", head + 'colour = "red"\n')
        self.assertIn("'colour' is not a [package] key; the keys are name, version, output,"
                      " targets, quiet, os and reaches", self.congo("build", cwd=pkg, ok=False).stderr)
        # A program has no kernels to build: they go in a library it imports
        write(pkg / "congo.toml", '[package]\nname = "lib1"\nversion = "0.1.0"\n'
                                  'output = "executable"\ntargets = ["native", "gpu"]\n')
        self.assertIn('[package] targets names "gpu", and an executable is not built for the'
                      ' GPU: put its kernels in its gpu/ folder, or in a library package it imports',
                      self.congo("build", cwd=pkg, ok=False).stderr)
        # ["native"] is what a manifest without the key says: no GPU build
        write(pkg / "congo.toml", head + 'targets = ["native"]\n')
        run = self.congo("build", cwd=pkg)
        self.assertNotIn("for the GPU", run.stdout)

    def test_kernels_are_built_and_copied_beside_each_program(self):
        pkgs = self.root / "pkgs"
        self.registry(pkgs)
        kern = self.package(pkgs / "kern", "kern", self.KERN)
        run = self.congo("build", cwd=kern)
        self.assertIn(f"Compiling kern v0.1.0 for the GPU ({kern})", run.stdout)
        out = kern / "build" / "debug"
        self.assertIn(f"Finished debug library object {Path('build/debug/kern' + congo.OBJ_EXT)} and"
                      f" kernels {Path('build/debug/kern.spv')}", run.stdout)
        # One module, its kernel named as its function is; geomath, marked
        # but with no kernels of its own, has none built
        self.assertEqual(entry_points(out / "kern.spv"), ["scale"])
        self.assertFalse((out / "geomath.spv").exists())
        self.assertNotIn("geomath v0.1.0 for the GPU", run.stdout)
        # Compiled from a module that imports the package, so that conec finds
        # it and geomath on its search path and compiles both from source
        module = (out / "gpu" / "kern" / "kern_gpu.cone").read_text()
        self.assertIn("mod kern_gpu;\n\nimport kern;\n", module)
        # The release build's, in its own folder
        self.congo("build", "--release", cwd=kern)
        self.assertEqual(entry_points(kern / "build" / "release" / "kern.spv"), ["scale"])

        # check compiles the kernels for the GPU with conec's --check: it
        # reports and writes no .spv
        run = self.congo("check", cwd=kern)
        self.assertIn("Checking kern v0.1.0 for the GPU", run.stdout + run.stderr)

        # A program that imports kern gets kern.spv beside it, where it runs:
        # a lone file's, a package's, and each test's and example's
        write(self.root / "app.cone", self.PROGRAM.format(name="app"))
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertIn("Compiling kern v0.1.0 for the GPU", run.stdout)
        self.assertEqual(self.program_output(run), "half of 8 is 4\n")
        lone = lone_out(self, "app")
        self.assertEqual(entry_points(lone / "kern.spv"), ["scale"])
        self.assertTrue((lone / ("app.exe" if IS_WINDOWS else "app")).is_file())

        self.congo("new", "user", cwd=self.root)
        user = self.root / "user"
        write(user / "src" / "user.cone", self.PROGRAM.format(name="user"))
        run = self.congo("run", cwd=user)
        self.assertTrue((user / "build" / "debug" / "kern.spv").is_file())
        self.assertNotIn("Copying", run.stdout)

        write(kern / "tests" / "beside.cone", self.PROGRAM.format(name="beside"))
        write(kern / "tests" / "beside.out", "half of 8 is 4\nkern.spv is here\n")
        write(kern / "examples" / "show.cone", self.PROGRAM.format(name="show"))
        run = self.congo("test", cwd=kern)
        self.assertIn("test beside ... ok", run.stdout)
        self.assertIn("example show ... built", run.stdout)
        self.assertEqual(entry_points(out / "examples" / "show" / "kern.spv"), ["scale"])
        self.assertNotIn("Copying", run.stdout)
        # Its kernels validated, counted as a test, where spirv-val is on PATH;
        # only built, and said so, where it is not
        if shutil.which("spirv-val", path=self.env["PATH"]):
            self.assertIn("     kernels kern.spv ... valid\n", run.stdout)
            self.assertIn("kern: 2 tests: 2 passed, 0 failed; 1 example: 1 built", run.stdout)
            folder = Path(shutil.which("spirv-val", path=self.env["PATH"])).parent
            self.env["PATH"] = os.pathsep.join(
                p for p in self.env["PATH"].split(os.pathsep)
                if p and os.path.normcase(os.path.abspath(p)) != os.path.normcase(str(folder)))
            run = self.congo("test", cwd=kern)
        self.assertIn("     kernels kern.spv ... built, not validated: spirv-val, the Vulkan"
                      " SDK's, is not on PATH\n", run.stdout)
        self.assertIn("kern: 1 test: 1 passed, 0 failed; 1 example: 1 built", run.stdout)
        # A filter runs only the tests it names, and not the validation
        run = self.congo("test", "beside", cwd=kern)
        self.assertNotIn("kernels kern.spv", run.stdout)

    def test_kernels_are_found_in_source_only(self):
        # 'fn @compute' in a comment or a string is no kernel; and a package
        # not marked has none built, whatever its source holds
        pkgs = self.root / "pkgs"
        self.registry(pkgs)
        quiet = self.package(pkgs / "quiet", "quiet", """
            // fn @compute(64) scale(inv: Invocation, out: &mut Array[f32]) is not here
            mod quiet;

            pub fn said() &Array[u8] {
              "fn @compute(64)"
            }
            """)
        run = self.congo("build", cwd=quiet)
        self.assertNotIn("for the GPU", run.stdout)
        self.assertFalse((quiet / "build" / "debug" / "quiet.spv").exists())
        plain = self.package(pkgs / "kern", "kern", self.KERN, gpu=False)
        run = self.congo("build", cwd=plain)
        self.assertNotIn("for the GPU", run.stdout)
        self.assertFalse((plain / "build" / "debug" / "kern.spv").exists())

    def test_an_import_not_marked_is_refused(self):
        pkgs = self.root / "pkgs"
        self.registry(pkgs)
        self.package(pkgs / "plain", "plain", "mod plain;\n\npub fn one() i32 {\n  1i32\n}\n",
                     gpu=False)
        self.package(pkgs / "loose", "loose", "mod loose;\n\npub fn two() i32 {\n  2i32\n}\n",
                     gpu=False)
        mid = self.package(pkgs / "mid", "mid",
                           "mod mid;\n\nimport plain;\n\npub fn three() i32 {\n"
                           "  plain.one() + 2i32\n}\n")
        kern = self.package(pkgs / "kern", "kern", """
            mod kern;

            import mid;
            import loose;

            pub fn @compute(64) fill(inv: Invocation, out: &mut Array[i32]) {
              let i = usize.from(inv.globalId[0usize]);
              if i < out.len {
                out[i] = mid.three() + loose.two();
              }
            }
            """)
        run = self.congo("build", cwd=kern, ok=False)
        self.assertEqual(run.returncode, 1)
        where = Path("src") / "kern.cone"
        self.assertIn(
            "congo: error: kern is compiled for the GPU, and so is every package it imports,"
            " each of which must be marked for the GPU with targets = [\"native\", \"gpu\"] in"
            " its congo.toml; these are not:\n"
            f"    plain: kern imports mid at {where}:3; mid imports plain at"
            f" {mid / 'src' / 'mid.cone'}:3\n"
            f"    loose: kern imports loose at {where}:4\n", run.stderr)
        # Refused before anything is compiled
        self.assertNotIn("Compiling", run.stdout)
        self.assertFalse(list((kern / "build").rglob(f"*{congo.OBJ_EXT}")))
        # A marked package being built is refused the same way, kernels or none
        run = self.congo("build", cwd=mid, ok=False)
        self.assertIn("mid is compiled for the GPU, and so is every package it imports",
                      run.stderr)
        self.assertIn(f"    plain: mid imports plain at {Path('src') / 'mid.cone'}:3",
                      run.stderr)
        # A program that imports mid builds nothing for the GPU, and so is not
        write(self.root / "app.cone", "mod app;\n\nimport mid;\n\nfn main() i32 {\n"
                                      "  mid.three() - 3i32\n}\n")
        self.congo("run", "app.cone", cwd=self.root)

    def test_a_package_compiled_for_the_gpu_is_in_a_folder_named_for_it(self):
        # conec finds a package on its search path by its folder's name
        pkgs = self.root / "pkgs"
        self.registry(pkgs)
        kern = self.package(pkgs / "kernels", "kern", self.KERN)
        run = self.congo("build", cwd=kern, ok=False)
        self.assertIn(f"congo: error: kern's GPU build compiles kern from its source, which"
                      f" conec finds by its name on its package search path ({pkgs},"
                      f" {congo.REPO_PACKAGES}): there it finds no kern, not"
                      f" {kern / 'src' / 'kern.cone'}; it looks for a package in a folder"
                      f" named for it, and kern is in {kern}", run.stderr)


def sdl3_on_lib() -> bool:
    """Whether SDL3's import library is in a folder LIB lists, as a program
    over gpu needs to link (and its DLL, beside it, to run)."""
    return any((Path(folder) / "SDL3.lib").is_file()
               for folder in os.environ.get("LIB", "").split(os.pathsep) if folder)


class GpuFolder(unittest.TestCase):
    """A package's gpu/ folder, beside src/ [Jon 3 Oct 2026]: its modules,
    submodules of the package's root, compiled for the CPU as part of the
    package, and for the GPU without src/ into the package's one .spv; the
    folder checked against the GPU's rules as a marked package is, and gpu/
    refused any use of src/."""

    setUp = Scenarios.setUp
    tearDown = Scenarios.tearDown
    congo = Scenarios.congo
    program_output = Scenarios.program_output
    registry = Scenarios.registry

    # A module folder of gpu/: maths, with a file joining it
    MATHS = """
        mod maths;

        import geomath use *;

        pub fn half(x: f32) f32 {
          x * 0.5
        }
        """
    MATHS_MORE = """
        pub fn len(p: Vec3) f32 {
          p.length()
        }
        """
    # A module of one file in gpu/, importing its sister there, maths
    KERN = """
        mod kern;

        import geomath use Vec3;
        import maths;

        // A kernel: one invocation for each point
        pub fn @compute(64) scale(inv: Invocation, points: &Array[Vec3], out: &mut Array[f32]) {
          let i = usize.from(inv.globalId[0usize]);
          if i < out.len && i < points.len {
            out[i] = maths.half(maths.len(points[i]));
          }
        }
        """

    def package(self, folder: Path, name: str, source: str, output: str = "library",
                targets: str = "") -> Path:
        write(folder / "congo.toml", f'[package]\nname = "{name}"\nversion = "0.1.0"\n'
                                     f'output = "{output}"\n{targets}')
        write(folder / "src" / f"{name}.cone", source)
        return folder

    def gpu_modules(self, pkg: Path) -> None:
        write(pkg / "gpu" / "maths" / "maths.cone", self.MATHS)
        write(pkg / "gpu" / "maths" / "more.cone", self.MATHS_MORE)
        write(pkg / "gpu" / "kern.cone", self.KERN)

    def test_a_library_with_a_gpu_folder(self):
        pkgs = self.root / "pkgs"
        self.registry(pkgs)
        shapes = self.package(pkgs / "shapes", "shapes", """
            mod shapes;

            // gpu/'s modules are the root's submodules: reached by name, folded
            // by use, re-exported by pub use
            pub use maths half;

            pub fn quarter(x: f32) f32 {
              maths.half(user.halved(x))
            }
            """)
        # A module of src/ may import one of gpu/, its sister
        write(shapes / "src" / "user.cone", """
            mod user;

            import maths;

            pub fn halved(x: f32) f32 {
              maths.half(x)
            }
            """)
        self.gpu_modules(shapes)
        run = self.congo("build", cwd=shapes)
        self.assertIn(f"Compiling shapes v0.1.0 for the GPU ({shapes / 'gpu'})", run.stdout)
        out = shapes / "build" / "debug"
        self.assertIn(f"Finished debug library object {Path('build/debug/shapes' + congo.OBJ_EXT)} and"
                      f" kernels {Path('build/debug/shapes.spv')}", run.stdout)
        self.assertEqual(entry_points(out / "shapes.spv"), ["scale"])
        # For the CPU, gpu/'s modules are in the package's one description,
        # beside src/'s
        desc = (out / "shapes.conebuild").read_text()
        self.assertRegex(desc, r'\n    kern: \{\n        ".*/shapes/gpu/kern\.cone"\n')
        self.assertRegex(desc, r'\n    maths: \{\n        ".*/shapes/gpu/maths/maths\.cone"\n'
                               r'        ".*/shapes/gpu/maths/more\.cone"\n'
                               r'        import geomath: ')
        self.assertRegex(desc, r'\n    user: \{\n        ".*/shapes/src/user\.cone"\n')
        # For the GPU, a module importing each of gpu/'s, maths before kern,
        # which imports it, found where gpu/ leads the search path
        module = (out / "gpu" / "shapes" / "shapes_gpu.cone").read_text()
        self.assertIn("// The GPU build of shapes's gpu/ folder, written by Congo for conec;"
                      " rewritten\n", module)
        self.assertTrue(module.endswith("\nmod shapes_gpu;\n\nimport maths;\nimport kern;\n"),
                        module)
        self.congo("build", "--release", cwd=shapes)
        self.assertEqual(entry_points(shapes / "build" / "release" / "shapes.spv"), ["scale"])

        # A program that imports it calls gpu/'s functions through src/, and
        # gets shapes.spv beside it
        write(self.root / "app.cone", """
            mod app;

            import stdio;
            import shapes;

            fn main() i32 {
              if shapes.quarter(8.) == 2. && shapes.half(8.) == 4. {
                stdio.print <- "a quarter of 8 is 2\\n";
              }
              0i32
            }
            """)
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "a quarter of 8 is 2\n")
        lone = lone_out(self, "app")
        self.assertEqual(entry_points(lone / "shapes.spv"), ["scale"])

    def test_a_program_with_a_gpu_folder(self):
        # A program needs no targets to have a gpu/ folder, and its main never
        # reaches the GPU build: only gpu/ is compiled for the GPU
        self.congo("new", "app", cwd=self.root)
        app = self.root / "app"
        write(app / "src" / "app.cone", """
            mod app;

            import stdio;

            fn main() i32 {
              if maths.half(8.) == 4. {
                stdio.print <- "half of 8 is 4\\n";
              }
              0i32
            }
            """)
        self.gpu_modules(app)
        run = self.congo("run", cwd=app)
        self.assertIn(f"Compiling app v0.1.0 for the GPU ({app / 'gpu'})", run.stdout)
        self.assertEqual(self.program_output(run), "half of 8 is 4\n")
        self.assertEqual(entry_points(app / "build" / "debug" / "app.spv"), ["scale"])
        self.assertNotIn("import app;", (app / "build" / "debug" / "gpu" / "app" /
                                         "app_gpu.cone").read_text())
        # congo test validates its kernels, as a library's
        run = self.congo("test", cwd=app)
        self.assertIn("     kernels app.spv ... ", run.stdout)

    def test_gpu_may_not_use_src(self):
        pkgs = self.root / "pkgs"
        self.registry(pkgs)
        lib = self.package(pkgs / "lib", "lib", """
            mod lib;

            pub fn answer() i32 {
              42i32
            }
            """)
        write(lib / "src" / "helpers.cone", "mod helpers;\n\npub fn one() i32 {\n  1i32\n}\n")
        tail = (", and gpu/ may not use src/: gpu/ is compiled for the GPU without src/. Move"
                " what both need into gpu/, which src/ may use")
        kern = Path("gpu") / "kern.cone"
        helpers = Path("src") / "helpers.cone"
        for source, said in (
                ("mod kern;\n\nimport helpers;\n",
                 f"{kern}:3: import helpers: helpers is a module of lib's src/ ({helpers})"),
                ("mod kern;\n\nimport answer;\n",
                 f"{kern}:3: import answer: answer is no package, so it would be a name of"
                 f" lib's root module, in src/"),
                ("mod kern extends helpers;\n",
                 f"{kern}:1: extends helpers: helpers is a module of lib's src/ ({helpers})")):
            write(lib / "gpu" / "kern.cone", source)
            run = self.congo("build", cwd=lib, ok=False)
            self.assertEqual(run.returncode, 1)
            self.assertIn(f"congo: error: {said}{tail}\n", run.stderr)
            self.assertNotIn("Compiling", run.stdout)

    def test_what_gpu_may_not_hold_is_refused(self):
        pkgs = self.root / "pkgs"
        self.registry(pkgs)
        # src/ may print; gpu/ may not, since stdio is not marked for the GPU
        lib = self.package(pkgs / "lib", "lib", "mod lib;\n\nimport stdio;\n")
        write(lib / "gpu" / "kern.cone", """
            mod kern;

            import geomath;
            import stdio;

            pub fn @compute(64) fill(inv: Invocation, out: &mut Array[f32]) {
              let i = usize.from(inv.globalId[0usize]);
              if i < out.len {
                out[i] = 1.;
              }
            }
            """)
        run = self.congo("build", cwd=lib, ok=False)
        self.assertIn(
            "congo: error: lib's gpu/ folder is compiled for the GPU, and so is every package it"
            " imports, each of which must be marked for the GPU with targets = [\"native\","
            " \"gpu\"] in its congo.toml; these are not:\n"
            f"    stdio: lib imports stdio at {Path('gpu') / 'kern.cone'}:4\n", run.stderr)
        self.assertNotIn("Compiling", run.stdout)
        # What a GPU cannot do is the compiler's to refuse, anywhere in gpu/,
        # called by a kernel or not: here a function calling itself
        write(lib / "gpu" / "kern.cone", """
            mod kern;

            pub fn down(n: u32) u32 {
              if n == 0u32 {0u32} else {down(n - 1u32)}
            }

            pub fn @compute(64) fill(inv: Invocation, out: &mut Array[f32]) {
              let i = usize.from(inv.globalId[0usize]);
              if i < out.len {
                out[i] = 1.;
              }
            }
            """)
        run = self.congo("build", cwd=lib, ok=False)
        self.assertIn("Error 1256: On a GPU target a function may not call itself", run.stdout)
        self.assertIn(f"congo: error: could not compile lib for the GPU"
                      f" ({lib / 'build' / 'debug' / 'gpu' / 'lib' / 'lib_gpu.cone'})",
                      run.stderr)

    def test_a_gpu_folder_without_entry_points(self):
        pkgs = self.root / "pkgs"
        self.registry(pkgs)
        lib = self.package(pkgs / "lib", "lib", "mod lib;\n\npub use maths half;\n")
        write(lib / "gpu" / "maths" / "maths.cone", self.MATHS)
        run = self.congo("build", cwd=lib)
        self.assertNotIn("for the GPU", run.stdout)
        self.assertFalse((lib / "build" / "debug" / "lib.spv").exists())
        self.assertIn(f"Finished debug library object {Path('build/debug/lib' + congo.OBJ_EXT)}\n",
                      run.stdout)
        # Its imports are checked all the same
        write(lib / "gpu" / "maths" / "maths.cone", "mod maths;\n\nimport stdio;\n")
        run = self.congo("build", cwd=lib, ok=False)
        self.assertIn("lib's gpu/ folder is compiled for the GPU", run.stderr)

    def test_the_gpu_folder_is_laid_out_as_src_is(self):
        pkgs = self.root / "pkgs"
        self.registry(pkgs)
        lib = self.package(pkgs / "lib", "lib", "mod lib;\n")
        loose = lib / "gpu" / "loose.cone"
        write(loose, "pub fn one() i32 {\n  1i32\n}\n")
        self.assertIn(f"congo: error: {loose}: a file in gpu/ opens with its own 'mod' line, as"
                      f" a module of one file named for the file: gpu/ holds the package's GPU"
                      f" modules, and a file with no 'mod' line would join none\n",
                      self.congo("build", cwd=lib, ok=False).stderr)
        loose.unlink()
        bare = lib / "gpu" / "bare"
        write(bare / "one.cone", "pub fn one() i32 {\n  1i32\n}\n")
        self.assertIn(f"congo: error: {bare}: a folder in gpu/ is a module folder, holding its"
                      f" designated file, bare.cone: gpu/ holds the package's GPU modules, and"
                      f" a folder with none would be part of no module\n",
                      self.congo("build", cwd=lib, ok=False).stderr)
        shutil.rmtree(bare)
        write(lib / "src" / "twice.cone", "mod twice;\n")
        write(lib / "gpu" / "twice.cone", "mod twice;\n")
        self.assertIn(f"congo: error: {lib / 'gpu' / 'twice.cone'}: lib has two submodules"
                      f" named 'twice', this one in gpu/ and {lib / 'src' / 'twice.cone'} in"
                      f" src/; rename one\n", self.congo("build", cwd=lib, ok=False).stderr)
        (lib / "src" / "twice.cone").unlink()
        self.congo("build", cwd=lib)
        # gpu/ leads the GPU build's search path, so a module of it may not
        # take the name of a package that build compiles from source
        write(lib / "gpu" / "libc.cone", "mod libc;\n")
        write(lib / "gpu" / "kern.cone", "mod kern;\n\npub fn @compute(64) fill(inv: Invocation,"
                                         " out: &mut Array[f32]) {\n}\n")
        self.assertIn(f"congo: error: lib's GPU build compiles libc from its source, which conec"
                      f" finds by its name on its package search path ({lib / 'gpu'},"
                      f" {congo.REPO_PACKAGES}): there it finds {lib / 'gpu' / 'libc.cone'}, not"
                      f" {congo.REPO_PACKAGES / 'libc' / 'src' / 'libc.cone'}\n",
                      self.congo("build", cwd=lib, ok=False).stderr)
        (lib / "gpu" / "libc.cone").unlink()
        self.assertEqual(entry_points(lib / "build" / "debug" / "lib.spv")
                         if self.congo("build", cwd=lib) else [], ["fill"])
        # A package marked for the GPU is compiled for it whole: a gpu/ folder
        # there is refused
        write(lib / "congo.toml", '[package]\nname = "lib"\nversion = "0.1.0"\n'
                                  'output = "library"\ntargets = ["native", "gpu"]\n')
        self.assertIn(f"congo: error: {lib / 'gpu'}: lib is marked for the GPU (targets ="
                      f" [\"native\", \"gpu\"]), so all of it is compiled for the GPU already;"
                      f" a gpu/ folder is for a package that is not: move gpu/'s modules into"
                      f" src/, or take \"gpu\" out of targets\n",
                      self.congo("build", cwd=lib, ok=False).stderr)

    @unittest.skipUnless(IS_WINDOWS and sdl3_on_lib(),
                         "the sample needs SDL3.lib on LIB, a GPU driver with Vulkan 1.3, and"
                         " Windows")
    def test_the_sample_program_with_a_gpu_folder(self):
        # packages/gpupart: a program whose main dispatches gpu/'s kernel
        # through gpuwork and calls the same function on the CPU, every word
        # identical, bit for bit. Run from a copy, so the repository's
        # package folder gets no build/
        sample = self.root / "gpupart"
        shutil.copytree(congo.REPO_PACKAGES / "gpupart", sample,
                        ignore=shutil.ignore_patterns("build"))
        run = self.congo("run", cwd=sample)
        self.assertEqual(self.program_output(run),
                         "12288 values compared, 12288 identical\n14 checks passed\n")
        self.assertEqual(entry_points(sample / "build" / "debug" / "gpupart.spv"), ["fill"])

    @unittest.skipUnless(IS_WINDOWS and sdl3_on_lib(),
                         "the starship needs SDL3.lib on LIB, a GPU driver with Vulkan 1.3, and"
                         " Windows")
    def test_the_starship_meshed_on_the_gpu_as_on_the_cpu(self):
        # packages/starship: a part whose gpu/ holds its distance field and
        # the kernels that sample it and relax its mesh. In coarse cells, and
        # cut into slabs so that their joining is exercised, every level of
        # the frame and the membranes meshed on the GPU is the CPU's mesh:
        # the same counts and triangles, index for index, no sample of a
        # different sign, positions within a hundredth of a cell. The
        # program exits 0 only if each comparison held. Run from a copy, so
        # the repository's package folder gets no build/
        ship = self.root / "starship"
        shutil.copytree(congo.REPO_PACKAGES / "starship", ship,
                        ignore=shutil.ignore_patterns("build"))
        run = self.congo("run", "--release", "--", "--cell", "0.16", "--slab", "12", "--compare",
                         "--no-shots", cwd=ship)
        said = self.program_output(run)
        self.assertEqual(said.count("triangles: 0 indices different, in 0 quads"), 4, said)
        self.assertEqual(said.count(" 0 of a different sign"), 4, said)
        self.assertEqual(said.count(" 0 more than a hundredth of a cell"), 4, said)
        self.assertTrue(said.endswith("OK\n"), said)
        self.assertEqual(entry_points(ship / "build" / "release" / "starship.spv"),
                         ["blocks", "sample", "probe", "move", "shade", "recut", "layerEnd"])


def compiled(run: subprocess.CompletedProcess) -> list[str]:
    """The packages a build compiled, in order, from its 'Compiling' lines; a
    package's kernels as '<name> for the GPU'."""
    names = []
    for line in run.stdout.splitlines():
        words = line.split()
        if words[:1] == ["Compiling"]:
            names.append(words[1] + (" for the GPU" if "for the GPU" in line else ""))
    return names


class BuildCache(unittest.TestCase):
    """A compile is skipped where its key is unchanged since the last compile
    that succeeded in that build folder and its outputs are the files that
    compile wrote (README.md, "What a build does"). A stale object is the
    failure that matters: each scenario changes one thing a compile reads and
    checks that exactly the compiles that read it are done again, and that the
    program then does what its source now says."""

    setUp = Scenarios.setUp
    tearDown = Scenarios.tearDown
    program_output = Scenarios.program_output
    registry = Scenarios.registry

    # Hermetic: the compiler, its runtime and the packages every build reads
    # (libc, core, stdio) are copied once into a repository of this class's own,
    # with a copy of the Congo under test, so that nothing another process does
    # to the worktree (a merge, a relink of conestd, an edit in packages/) can
    # change what a scenario builds against. Congo finds its repository from
    # where it stands, so it is the copied one that it uses
    FAKE_PACKAGES = ("libc", "core", "stdio")

    @classmethod
    def setUpClass(cls):
        cls.repo_tmp = tempfile.TemporaryDirectory()
        repo = Path(cls.repo_tmp.name).resolve() / "repo"
        for name in cls.FAKE_PACKAGES:
            shutil.copytree(congo.REPO_PACKAGES / name, repo / "packages" / name,
                            ignore=shutil.ignore_patterns("build", ".congo-shared"))
        cls.conec = repo / congo.REPO_CONEC.relative_to(congo.REPO)
        cls.conec.parent.mkdir(parents=True)
        shutil.copy(congo.REPO_CONEC, cls.conec)       # with its mode: it must run on Linux
        conestd = congo.conestd_path(congo.REPO_CONEC)
        shutil.copyfile(conestd, cls.conec.parent / conestd.name)
        if CONGO_EXE:
            exe = repo / "tools" / "congo" / "build" / "debug" / Path(CONGO_EXE).name
            exe.parent.mkdir(parents=True)
            shutil.copyfile(CONGO_EXE, exe)
            exe.chmod(0o755)
            cls.CONGO = [str(exe)]
        else:
            script = repo / "tools" / "congo" / "congo.py"
            script.parent.mkdir(parents=True)
            shutil.copyfile(HERE / "congo.py", script)
            cls.CONGO = [sys.executable, str(script)]

    @classmethod
    def tearDownClass(cls):
        cls.repo_tmp.cleanup()

    def congo(self, *args: str, cwd: Path, ok: bool = True) -> subprocess.CompletedProcess:
        run = subprocess.run([*self.CONGO, *args], cwd=cwd, env=self.env,
                             capture_output=True, text=True)
        if ok and run.returncode != 0:
            self.fail(f"congo {' '.join(args)} failed ({run.returncode}):\n"
                      f"{run.stdout}{run.stderr}")
        return run

    LEAF = """
        mod leaf;

        pub fn value() i64 {{
          {value}i64
        }}
        {more}"""

    ALL = ["libc", "core", "stdio", "leaf", "mid", "app"]

    def chain(self) -> Path:
        """leaf, a library; mid, a library importing leaf; app, a program
        importing mid, which prints mid.twice()."""
        pkgs = self.root / "pkgs"
        self.registry(pkgs)
        for name in ("leaf", "mid"):
            write(pkgs / name / "congo.toml",
                  f'[package]\nname = "{name}"\nversion = "0.1.0"\noutput = "library"\n')
        self.set_leaf(10)
        write(pkgs / "mid" / "src" / "mid.cone", """
            mod mid;

            import leaf;

            pub fn twice() i64 {
              leaf.value() * 2i64
            }
            """)
        app = self.root / "app"
        write(app / "congo.toml",
              '[package]\nname = "app"\nversion = "0.1.0"\noutput = "executable"\n')
        self.set_app("")
        return app

    def set_leaf(self, value: int, more: str = "") -> None:
        write(self.root / "pkgs" / "leaf" / "src" / "leaf.cone",
              self.LEAF.format(value=value, more=more))

    def set_app(self, plus: str) -> None:
        write(self.root / "app" / "src" / "app.cone", f"""
            mod app;

            import stdio;
            import mid;

            fn main() i32 {{
              stdio.print <- mid.twice(){plus};
              stdio.print <- "\\n";
              0i32
            }}
            """)

    def run_app(self, app: Path, *args: str) -> tuple[list[str], str]:
        run = self.congo("run", *args, cwd=app)
        return compiled(run), self.program_output(run)

    @time_limit(1800)       # the longest: 444 s in a gate on a busy machine
    def test_only_what_reads_a_change_is_compiled_again(self):
        app = self.chain()
        out = app / "build" / "debug"
        self.assertEqual(self.run_app(app), (self.ALL, "20\n"))
        # Nothing changed: nothing compiled, the program linked and run
        self.assertEqual(self.run_app(app), ([], "20\n"))
        for name in self.ALL:
            key = (out / f"{name}.key").read_text(encoding="utf-8")
            self.assertTrue(key.startswith("congo build key 1\nkey "), name)
            self.assertIn(f"output {congo.content_hash(out / f'{name}{congo.OBJ_EXT}')} ", key)
        # The key's inputs: conec and conestd by content, the command line,
        # the environment conec reads, the manifest, the description, every
        # source and every include file the description names
        mid_key = (out / "mid.key").read_text(encoding="utf-8")
        for kind in ("conec", "conestd", "command", "env CONE_PACKAGES", "manifest",
                     "description", "source", "include"):
            self.assertRegex(mid_key, rf"(?m)^{kind}[ =]", kind)
        self.assertIn(str(out / "leaf.cone"), mid_key)
        # One line of the program: the program alone
        self.set_app(" + 1i64")
        self.assertEqual(self.run_app(app), (["app"], "21\n"))
        # A body of an import changed, its include file not: the import alone,
        # and the program links its new object
        before = (out / "leaf.cone").read_bytes()
        self.set_leaf(11)
        self.assertEqual(self.run_app(app), (["leaf"], "23\n"))
        self.assertEqual((out / "leaf.cone").read_bytes(), before)
        # An interface changed: the import, and everything whose description
        # names its include file, mid directly and app among its package lines
        self.set_leaf(11, "\npub fn extra() i64 {\n  1i64\n}\n")
        self.assertEqual(self.run_app(app), (["leaf", "mid", "app"], "23\n"))
        self.assertNotEqual((out / "leaf.cone").read_bytes(), before)
        # An object or an include file gone, or not the file its compile wrote:
        # that package. An include file regenerated the same as before
        # compiles nothing after it
        (out / f"mid{congo.OBJ_EXT}").unlink()
        self.assertEqual(self.run_app(app), (["mid"], "23\n"))
        (out / "leaf.cone").unlink()
        self.assertEqual(self.run_app(app), (["leaf"], "23\n"))
        stdio_obj = out / f"stdio{congo.OBJ_EXT}"
        stdio_obj.write_bytes(stdio_obj.read_bytes() + b"\0")
        self.assertEqual(self.run_app(app), (["stdio"], "23\n"))
        # A key file gone, or not one this Congo reads
        (out / "core.key").unlink()
        (out / "libc.key").write_text("congo build key 0\n", encoding="utf-8")
        self.assertEqual(self.run_app(app), (["libc", "core"], "23\n"))
        # The manifest is part of the key, though this change compiles the same
        write(self.root / "pkgs" / "mid" / "congo.toml",
              '[package]\nname = "mid"\nversion = "0.1.0"\noutput = "library"\n'
              'targets = ["native"]\n')
        self.assertEqual(self.run_app(app), (["mid"], "23\n"))
        # A file added to a package changes its description: that package;
        # and its include file, whose banner names the files it was made
        # from, so what reads that
        write(self.root / "pkgs" / "mid" / "src" / "more.cone",
              "fn helper() i64 {\n  3i64\n}\n")
        self.assertEqual(self.run_app(app), (["mid", "app"], "23\n"))
        self.assertIn("from mid.cone and more.cone", (out / "mid.cone").read_text())
        # --no-cache compiles everything, and records keys that stand
        self.assertEqual(self.run_app(app, "--no-cache"), (self.ALL, "23\n"))
        self.assertEqual(self.run_app(app), ([], "23\n"))
        # congo clean deletes the keys with the build folder
        self.congo("clean", cwd=app)
        self.assertEqual(self.run_app(app), (self.ALL, "23\n"))
        # A body a dependent carries is part of what the dependent reads: an
        # inline body and a generic body travel whole in the include file, so
        # changing either compiles mid, which uses them, again; a plain body
        # does not (above). Only the include file in the key makes that so
        def bodies(inline: int, generic: int) -> str:
            return (f"\npub fn inl(x: i64) i64 inline {{\n  x + {inline}i64\n}}\n"
                    f"\npub fn gen[T](v: T, k: i64) i64 {{\n  k + {generic}i64\n}}\n")
        write(self.root / "pkgs" / "mid" / "src" / "mid.cone", """
            mod mid;

            import leaf;

            pub fn twice() i64 {
              leaf.value() * 2i64
            }

            pub fn bodies() i64 {
              leaf.inl(1i64) + leaf.gen(5i64, 2i64)
            }
            """)
        (self.root / "pkgs" / "mid" / "src" / "more.cone").unlink()
        self.set_leaf(11, bodies(10, 100))
        self.set_app(" + mid.bodies()")
        self.run_app(app)
        self.assertEqual(self.run_app(app), ([], "135\n"))
        # The inline body changed: leaf, mid, whose object holds a copy, and
        # app, whose key holds the include file of every package it reaches
        self.set_leaf(11, bodies(20, 100))
        self.assertEqual(self.run_app(app), (["leaf", "mid", "app"], "145\n"))
        # The generic body changed: the same
        self.set_leaf(11, bodies(20, 200))
        self.assertEqual(self.run_app(app), (["leaf", "mid", "app"], "245\n"))
        # A plain body, for contrast: leaf alone
        self.set_leaf(12, bodies(20, 200))
        self.assertEqual(self.run_app(app), (["leaf"], "247\n"))

    def test_each_mode_and_each_set_of_defines(self):
        app = self.chain()
        write(app / "src" / "app.cone", """
            mod app;

            import stdio;
            import mid;

            fn main() i32 {
              let n = #if #define("N") == 5 {5i32} #elif #define("N") == 6 {6i32} #else {0i32};
              stdio.print <- mid.twice() + n;
              stdio.print <- "\\n";
              0i32
            }
            """)
        self.assertEqual(self.run_app(app), (self.ALL, "20\n"))
        # Release builds into a folder of its own, its own cache
        self.assertEqual(self.run_app(app, "--release"), (self.ALL, "20\n"))
        self.assertEqual(self.run_app(app), ([], "20\n"))
        self.assertEqual(self.run_app(app, "--release"), ([], "20\n"))
        # The defines are on every compile's command line, so in every key: a
        # build with other defines compiles everything again, in the same folder
        self.assertEqual(self.run_app(app, "-D", "N=5"), (self.ALL, "25\n"))
        self.assertEqual(self.run_app(app, "-D", "N=5"), ([], "25\n"))
        self.assertEqual(self.run_app(app, "-D", "N=6"), (self.ALL, "26\n"))
        self.assertEqual(self.run_app(app), (self.ALL, "20\n"))
        self.assertEqual(self.run_app(app, "--release"), ([], "20\n"))

    def test_a_changed_embedded_file_recompiles(self):
        # '#embed("path")' reads a file at compile time, so the file is an
        # input of the compile that names it: changed, that package is compiled
        # again and the program shows the new bytes; an untouched file is not
        app = self.chain()
        pkgs = self.root / "pkgs"
        write(pkgs / "leaf" / "src" / "data.txt", "abcde")
        write(pkgs / "leaf" / "src" / "leaf.cone", """
            mod leaf;

            pub fn value() i64 {
              let t: &str = #embed("data.txt");
              i64.from(t.len)
            }
            """)
        self.assertEqual(self.run_app(app), (self.ALL, "10\n"))
        self.assertEqual(self.run_app(app), ([], "10\n"))
        write(pkgs / "leaf" / "src" / "data.txt", "abcdefgh")
        self.assertEqual(self.run_app(app), (["leaf"], "16\n"))
        self.assertEqual(self.run_app(app), ([], "16\n"))

    def test_the_embed_scan_passes_non_ascii_text(self):
        # The scan for '#embed' reads the source by bytes: non-ASCII text
        # (two, three and four byte characters) before and after the word does
        # not split a character, and the embedded file is still found
        app = self.chain()
        pkgs = self.root / "pkgs"
        write(pkgs / "leaf" / "src" / "data.txt", "abcde")
        write(pkgs / "leaf" / "src" / "leaf.cone", """
            mod leaf;

            // café — ✓ \U0001F600
            pub fn value() i64 {
              let t: &str = #embed("data.txt");
              // naïve — ✓ \U0001F600 café
              i64.from(t.len)
            }
            // ééé
            """)
        self.assertEqual(self.run_app(app), (self.ALL, "10\n"))
        self.assertEqual(self.run_app(app), ([], "10\n"))
        write(pkgs / "leaf" / "src" / "data.txt", "abcdefgh")
        self.assertEqual(self.run_app(app), (["leaf"], "16\n"))

    def test_an_environment_variable_conec_reads_recompiles(self):
        # CONE_NO_NOALIAS changes the code conec makes without changing any
        # file or command line, so it is in every key
        app = self.chain()
        self.assertEqual(self.run_app(app), (self.ALL, "20\n"))
        self.assertEqual(self.run_app(app), ([], "20\n"))
        self.env["CONE_NO_NOALIAS"] = "1"
        self.assertEqual(self.run_app(app), (self.ALL, "20\n"))
        self.assertEqual(self.run_app(app), ([], "20\n"))
        del self.env["CONE_NO_NOALIAS"]
        self.assertEqual(self.run_app(app), (self.ALL, "20\n"))

    def test_another_conec_or_conestd_compiles_everything(self):
        app = self.chain()
        tools = self.root / "tools"
        tools.mkdir()
        conec = tools / self.conec.name
        shutil.copy(self.conec, conec)
        conestd = tools / congo.conestd_path(self.conec).name
        shutil.copyfile(congo.conestd_path(self.conec), conestd)
        self.env["CONEC"] = str(conec)
        self.assertEqual(self.run_app(app), (self.ALL, "20\n"))
        self.assertEqual(self.run_app(app), ([], "20\n"))
        # conec rebuilt where it stands: another file by its content, whatever
        # its time. A byte after the end of an executable changes nothing it does
        with conec.open("ab") as file:
            file.write(b"\0")
        self.assertEqual(self.run_app(app), (self.ALL, "20\n"))
        self.assertEqual(self.run_app(app), ([], "20\n"))
        # conestd likewise. Built as a library, mid is not linked with it
        mid = self.root / "pkgs" / "mid"
        self.assertEqual(compiled(self.congo("build", cwd=mid)), ["libc", "core", "leaf", "mid"])
        self.assertEqual(compiled(self.congo("build", cwd=mid)), [])
        with conestd.open("ab") as file:
            file.write(b"\0")
        self.assertEqual(compiled(self.congo("build", cwd=mid)), ["libc", "core", "leaf", "mid"])
        # Another conec, at another path
        del self.env["CONEC"]
        self.assertEqual(self.run_app(app), (self.ALL, "20\n"))

    def test_two_compilers_keep_separate_lone_builds(self):
        """A lone file built by two compilers keeps a build for each, in
        lone/<file>-<hash>/<c8>/: switching between them recompiles nothing
        after each has built once, and one's objects are never the other's."""
        write(self.root / "twice.cone", """
            mod twice;

            import stdio use *;

            fn main() i32 {
              print <- "twice\\n";
              0i32
            }
            """)
        tools = self.root / "tools"
        tools.mkdir()
        other = tools / self.conec.name
        shutil.copy(self.conec, other)
        shutil.copyfile(congo.conestd_path(self.conec),
                        tools / congo.conestd_path(self.conec).name)
        with other.open("ab") as file:      # another file by its content, doing what conec does
            file.write(b"\0")
        a, b = dict(self.env), dict(self.env, CONEC=str(other))
        a.pop("CONEC", None)

        def run(env):
            self.env = env
            return self.congo("run", "twice.cone", cwd=self.root)

        first = compiled(run(a))
        self.assertIn("twice", first)
        self.assertIn("twice", compiled(run(b)))        # its own build, made once
        self.assertEqual(compiled(run(a)), [])          # back to the first: nothing again
        self.assertEqual(compiled(run(b)), [])
        self.assertEqual(self.program_output(run(a)), "twice\n")
        folders = sorted(p.name for p in next((self.root / "home" / "lone").glob("twice-*")).iterdir())
        self.assertEqual(folders, sorted([compiler_folder(a, self.conec), compiler_folder(b, self.conec)]))
        self.assertNotEqual(compiler_folder(a, self.conec), compiler_folder(b, self.conec))
        # 'congo clean' on the file removes every compiler's build
        self.congo("clean", "twice.cone", cwd=self.root)
        self.assertEqual(list((self.root / "home" / "lone").iterdir()), [])

    def wrapper(self) -> Path:
        """A conec that runs the repository's, and then, where
        CONGO_TEST_CLOBBER names a file, writes over it as a compile killed
        half-way would leave it and ends with a failure; and where
        CONGO_TEST_HANG names a folder, says so there first and waits for
        'release' to appear in it, so that Congo can be killed while it runs."""
        tools = self.root / "wrap"
        if IS_WINDOWS:
            script = tools / "conec.bat"
            write(script, f"""
                @echo off
                "{self.conec}" %*
                set status=%errorlevel%
                if defined CONGO_TEST_EDIT copy /y "%CONGO_TEST_EDIT_FROM%" "%CONGO_TEST_EDIT%" >nul
                if not defined CONGO_TEST_CLOBBER exit /b %status%
                echo half-written> "%CONGO_TEST_CLOBBER%"
                if not defined CONGO_TEST_HANG exit /b 1
                echo started> "%CONGO_TEST_HANG%\\started"
                :wait
                if exist "%CONGO_TEST_HANG%\\release" goto done
                ping -n 2 127.0.0.1 >nul
                goto wait
                :done
                echo done> "%CONGO_TEST_HANG%\\done"
                exit /b 1
                """)
        else:
            script = tools / "conec"
            write(script, f"""
                #!/bin/sh
                "{self.conec}" "$@"
                status=$?
                [ -n "$CONGO_TEST_EDIT" ] && cp "$CONGO_TEST_EDIT_FROM" "$CONGO_TEST_EDIT"
                [ -z "$CONGO_TEST_CLOBBER" ] && exit $status
                echo half-written > "$CONGO_TEST_CLOBBER"
                [ -z "$CONGO_TEST_HANG" ] && exit 1
                echo started > "$CONGO_TEST_HANG/started"
                while [ ! -f "$CONGO_TEST_HANG/release" ]; do sleep 0.2; done
                echo done > "$CONGO_TEST_HANG/done"
                exit 1
                """)
            script.chmod(0o755)
        return script

    def test_a_package_changed_during_the_build_is_refused_by_name(self):
        """The source of app changes while the build compiles what it needs
        (a merge into the folder a long build reads): app's description would
        be written from the scan before the change, so Congo refuses, naming
        the cause (row 1544, as row 1537 for congo.py)."""
        app = self.chain()
        self.env["CONEC"] = str(self.wrapper())
        self.env["CONESTD"] = str(congo.conestd_path(self.conec))
        later = self.root / "app-later.cone"
        write(later, """
            mod app;

            import stdio;
            import mid;
            import libc;

            fn main() i32 {
              stdio.print <- mid.twice();
              stdio.print <- "\\n";
              0i32
            }
            """)
        self.env["CONGO_TEST_EDIT"] = str(app / "src" / "app.cone")
        self.env["CONGO_TEST_EDIT_FROM"] = str(later)
        run = self.congo("run", cwd=app, ok=False)
        self.assertNotEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn("changed since Congo read it", run.stderr)
        self.assertIn("package app", run.stderr)

    def test_a_nested_module_changed_during_the_build_is_refused(self):
        """The same, where the file that changes belongs to a module two levels
        down (app > sub > deep): the comparison sees nesting, so Congo
        refuses."""
        app = self.chain()
        self.env["CONEC"] = str(self.wrapper())
        self.env["CONESTD"] = str(congo.conestd_path(self.conec))
        write(app / "src" / "sub" / "sub.cone", """
            mod sub;
            """)
        deep = app / "src" / "sub" / "deep.cone"
        write(deep, """
            mod deep;
            """)
        later = self.root / "deep-later.cone"
        write(later, """
            mod deep;

            import libc;
            """)
        self.env["CONGO_TEST_EDIT"] = str(deep)
        self.env["CONGO_TEST_EDIT_FROM"] = str(later)
        run = self.congo("run", cwd=app, ok=False)
        self.assertNotEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn("changed since Congo read it", run.stderr)
        self.assertIn("package app", run.stderr)

    def test_a_compile_that_fails_or_is_killed_leaves_no_key(self):
        app = self.chain()
        out = app / "build" / "debug"
        self.env["CONEC"] = str(self.wrapper())
        self.env["CONESTD"] = str(congo.conestd_path(self.conec))
        self.assertEqual(self.run_app(app), (self.ALL, "20\n"))
        self.assertTrue((out / "leaf.key").is_file())
        # conec ends with a failure, its object half-written: no key. With the
        # source put back as it was, its key is the one recorded before, and
        # leaf is compiled again all the same
        self.set_leaf(11)
        self.env["CONGO_TEST_CLOBBER"] = str(out / f"leaf{congo.OBJ_EXT}")
        run = self.congo("run", cwd=app, ok=False)
        self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
        self.assertIn("could not compile leaf", run.stderr)
        self.assertFalse((out / "leaf.key").exists())
        del self.env["CONGO_TEST_CLOBBER"]
        self.set_leaf(10)
        self.assertEqual(self.run_app(app), (["leaf"], "20\n"))
        # Congo itself killed while conec runs: the key was removed before
        # conec started
        self.set_leaf(12)
        hang = self.root / "hang"
        hang.mkdir()
        self.env["CONGO_TEST_CLOBBER"] = str(out / f"leaf{congo.OBJ_EXT}")
        self.env["CONGO_TEST_HANG"] = str(hang)
        killed = subprocess.Popen([*self.CONGO, "run"], cwd=app, env=self.env,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            until = time.monotonic() + 600
            while not (hang / "started").exists():
                self.assertIsNone(killed.poll(), "congo ended before conec was killed")
                self.assertLess(time.monotonic(), until, "conec never started")
                time.sleep(0.2)
            self.assertFalse((out / "leaf.key").exists())
        finally:
            killed.kill()
            killed.wait()
            (hang / "release").write_text("go\n")
        until = time.monotonic() + 60
        while not (hang / "done").exists() and time.monotonic() < until:
            time.sleep(0.2)
        del self.env["CONGO_TEST_CLOBBER"], self.env["CONGO_TEST_HANG"]
        self.assertFalse((out / "leaf.key").exists())
        self.set_leaf(10)
        self.assertEqual(self.run_app(app), (["leaf"], "20\n"))
        self.assertEqual(self.run_app(app), ([], "20\n"))

    @staticmethod
    @contextlib.contextmanager
    def unreadable(path: Path):
        """A file that exists, with its content as it was, that no other process
        can read: held open without sharing on Windows, mode 000 elsewhere."""
        if IS_WINDOWS:
            import ctypes
            kernel = ctypes.WinDLL("kernel32", use_last_error=True)
            kernel.CreateFileW.restype = ctypes.c_void_p
            kernel.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32,
                                           ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32,
                                           ctypes.c_void_p]
            kernel.CloseHandle.argtypes = [ctypes.c_void_p]
            handle = kernel.CreateFileW(str(path), 0x80000000, 0, None, 3, 0, None)
            if handle in (None, ctypes.c_void_p(-1).value):
                raise OSError(f"cannot lock {path}")
            try:
                yield
            finally:
                kernel.CloseHandle(handle)
        else:
            mode = path.stat().st_mode
            path.chmod(0)
            try:
                try:
                    path.read_bytes()
                except PermissionError:
                    pass
                else:
                    raise unittest.SkipTest("this user reads a file of mode 000")
                yield
            finally:
                path.chmod(mode)

    def test_a_source_that_cannot_be_read_fails_the_build_not_a_cache_hit(self):
        # A cache must never hit on content it did not see: a file Congo cannot
        # read stops the build, naming the file and what the system said
        app = self.chain()
        out = app / "build" / "debug"
        self.assertEqual(self.run_app(app), (self.ALL, "20\n"))
        # leaf's include file, which mid and app compile against: Congo reads it
        # for their keys alone, so it is the hash that finds it unreadable
        leaf = out / "leaf.cone"
        keys ={name: (out / f"{name}.key").read_bytes() for name in self.ALL}
        with self.unreadable(leaf):
            run = self.congo("run", cwd=app, ok=False)
        self.assertNotEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn("leaf.cone", run.stderr)
        self.assertRegex(run.stderr, r"(?i)denied|being used|cannot access|permission")
        self.assertNotIn("Running", run.stdout)       # no program run from a build that was not
        self.assertEqual(compiled(run), [])
        self.assertEqual({name: (out / f"{name}.key").read_bytes() for name in self.ALL}, keys)
        # Readable again, unchanged: nothing compiled
        self.assertEqual(self.run_app(app), ([], "20\n"))

    def test_a_test_program_is_compiled_only_when_it_changes(self):
        pkg = self.root / "counter"
        write(pkg / "congo.toml",
              '[package]\nname = "counter"\nversion = "0.1.0"\noutput = "library"\n')
        write(pkg / "src" / "counter.cone",
              "mod counter;\n\npub fn twice(n: i64) i64 {\n  n * 2i64\n}\n")
        test = ("mod {name};\n\nimport stdio;\nimport counter;\n\nfn main() i32 {{\n"
                "  stdio.print <- counter.twice({n}i64);\n  stdio.print <- \"\\n\";\n"
                "  0i32\n}}\n")
        write(pkg / "tests" / "one.cone", test.format(name="one", n=1))
        write(pkg / "tests" / "one.out", "2\n")
        write(pkg / "tests" / "two.cone", test.format(name="two", n=2))
        write(pkg / "tests" / "two.out", "4\n")
        out = pkg / "build" / "debug"

        def stamps() -> dict[str, int]:
            """When each object was written: only to see whether it was again."""
            return {name: (out / sub / f"{name}{congo.OBJ_EXT}").stat().st_mtime_ns
                    for name, sub in (("counter", "."), ("one", "tests/one"),
                                      ("two", "tests/two"))}

        first = self.congo("test", cwd=pkg)
        # stdio, which the tests import and the package does not, after it
        self.assertEqual(compiled(first), ["libc", "core", "counter", "stdio"])
        self.assertIn("counter: 2 tests: 2 passed, 0 failed", first.stdout)
        before = stamps()
        second = self.congo("test", cwd=pkg)
        self.assertEqual(compiled(second), [])
        self.assertIn("counter: 2 tests: 2 passed, 0 failed", second.stdout)
        self.assertEqual(stamps(), before)
        # One test changed: that test's program alone
        write(pkg / "tests" / "two.cone", test.format(name="two", n=3))
        write(pkg / "tests" / "two.out", "6\n")
        third = self.congo("test", cwd=pkg)
        self.assertIn("counter: 2 tests: 2 passed, 0 failed", third.stdout)
        after = stamps()
        self.assertEqual((after["counter"], after["one"]), (before["counter"], before["one"]))
        self.assertNotEqual(after["two"], before["two"])

    def test_kernels_are_compiled_when_what_they_compile_from_changes(self):
        # kern's kernel calls scale.factor(): kern's object is compiled
        # against scale's include file, but its kernels from scale's source
        pkgs = self.root / "pkgs"
        self.registry(pkgs)
        for name in ("scale", "kern"):
            write(pkgs / name / "congo.toml",
                  f'[package]\nname = "{name}"\nversion = "0.1.0"\noutput = "library"\n'
                  f'targets = ["native", "gpu"]\n')
        factor = "mod scale;\n\npub fn factor() f32 {{\n  {f}\n}}\n"
        write(pkgs / "scale" / "src" / "scale.cone", factor.format(f="0.5"))
        write(pkgs / "kern" / "src" / "kern.cone", """
            mod kern;

            import scale;

            pub fn @compute(64) halve(inv: Invocation, out: &mut Array[f32]) {
              let i = usize.from(inv.globalId[0usize]);
              if i < out.len {
                out[i] = out[i] * scale.factor();
              }
            }
            """)
        kern = pkgs / "kern"
        spv = kern / "build" / "debug" / "kern.spv"
        run = self.congo("build", cwd=kern)
        self.assertEqual(compiled(run), ["libc", "core", "scale", "kern", "kern for the GPU"])
        first = spv.read_bytes()
        self.assertEqual(compiled(self.congo("build", cwd=kern)), [])
        self.assertEqual(entry_points(spv), ["halve"])
        # A body of scale: scale's object, and kern's kernels, which inline it.
        # kern's own object reads scale's include file alone, which is the same
        write(pkgs / "scale" / "src" / "scale.cone", factor.format(f="0.25"))
        self.assertEqual(compiled(self.congo("build", cwd=kern)), ["scale", "kern for the GPU"])
        self.assertNotEqual(spv.read_bytes(), first)
        # The kernels gone, or not the file their compile wrote: they alone
        spv.unlink()
        self.assertEqual(compiled(self.congo("build", cwd=kern)), ["kern for the GPU"])
        spv.write_bytes(spv.read_bytes() + b"\0")
        self.assertEqual(compiled(self.congo("build", cwd=kern)), ["kern for the GPU"])
        self.assertEqual(entry_points(spv), ["halve"])
        self.assertEqual(compiled(self.congo("build", "--no-cache", cwd=kern)),
                         ["libc", "core", "scale", "kern", "kern for the GPU"])

    def test_an_unreadable_source_stops_the_build_in_one_line(self) -> None:
        """A source the build cannot read after a good build stops it with
        'congo: error: readFile <path>: <reason>', not a traceback. (Overlaps
        the Cone Congo's test of the same message; the two may be folded.)"""
        if os.name != "nt" and os.geteuid() == 0:
            self.skipTest("root can read a file whatever its mode")
        app = self.chain()
        self.congo("build", cwd=app)
        leaf = self.root / "pkgs" / "leaf" / "src" / "leaf.cone"
        handle = None
        if os.name == "nt":
            import ctypes
            from ctypes import wintypes
            create = ctypes.windll.kernel32.CreateFileW
            create.restype = wintypes.HANDLE
            create.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                               wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
            handle = create(str(leaf), 0x80000000, 0, None, 3, 0x80, None)  # no sharing
            self.assertNotEqual(handle, wintypes.HANDLE(-1).value)
        else:
            leaf.chmod(0)
        try:
            run = self.congo("build", cwd=app, ok=False)
        finally:
            if handle is not None:
                ctypes.windll.kernel32.CloseHandle(handle)
            else:
                leaf.chmod(0o644)
        self.assertNotEqual(run.returncode, 0)
        lines = [l for l in run.stderr.splitlines() if l.strip()]
        self.assertEqual(len(lines), 1, run.stderr)
        self.assertRegex(lines[0], r"^congo: error: readFile .*leaf\.cone: Permission denied$")
        self.assertNotIn("Traceback", run.stderr)


def clean_environment() -> dict[str, str]:
    """This process's environment as a plain console's would be: no Visual
    Studio environment (a test may run in one) and no link.exe on PATH, so
    that Congo takes the environment from vcvars64.bat, or its cache of it.
    PATH holds Windows' own folders and Python's."""
    keep = ("SystemRoot", "SystemDrive", "windir", "ComSpec", "PATHEXT", "TEMP", "TMP",
            "USERPROFILE", "USERNAME", "HOMEDRIVE", "HOMEPATH", "APPDATA", "LOCALAPPDATA",
            "ProgramData", "ProgramFiles", "ProgramFiles(x86)", "ProgramW6432",
            "CommonProgramFiles", "CommonProgramFiles(x86)", "NUMBER_OF_PROCESSORS",
            "PROCESSOR_ARCHITECTURE", "OS", "CONGO_VCVARS_TIMEOUT", "CONGO_HOME")
    env = {k: os.environ[k] for k in keep if k in os.environ}
    root = env.get("SystemRoot", r"C:\Windows")
    env["PATH"] = ";".join([str(Path(sys.executable).parent), rf"{root}\System32", root,
                            rf"{root}\System32\Wbem",
                            rf"{root}\System32\WindowsPowerShell\v1.0"])
    return env


class SharedLibraries(unittest.TestCase):
    """'congo test' over a folder of packages compiles each library once for the
    run, in .congo-shared/ in that folder, not once for every package. A wrong
    share is a package linked against a library built for another
    configuration, so the scenarios are those where a share would be wrong:
    other -D defines, a changed source, a library that does not compile."""

    setUp = Scenarios.setUp
    tearDown = Scenarios.tearDown
    congo = Scenarios.congo
    registry = Scenarios.registry

    LEAF = """
        mod leaf;

        pub fn value() i64 {{
          #if #define("N") == 5 {{5i64}} #else {{{other}i64}}
        }}
        {more}"""

    def folders(self, other: int = 1, more: str = "") -> Path:
        """Two folders of packages: libs/, which holds leaf and is only read,
        and pkgs/, which holds one and two, each a library importing leaf and
        with a test that prints leaf.value() through it. Returns pkgs/."""
        libs, pkgs = self.root / "libs", self.root / "pkgs"
        self.registry(libs, pkgs)
        write(libs / "leaf" / "congo.toml",
              '[package]\nname = "leaf"\nversion = "0.1.0"\noutput = "library"\n')
        self.set_leaf(other, more)
        for name in ("one", "two"):
            write(pkgs / name / "congo.toml",
                  f'[package]\nname = "{name}"\nversion = "0.1.0"\noutput = "library"\n')
            write(pkgs / name / "src" / f"{name}.cone", f"""
                mod {name};

                import leaf;

                pub fn value() i64 {{
                  leaf.value()
                }}
                """)
            write(pkgs / name / "tests" / "show.cone", f"""
                mod show;

                import stdio use *;
                import {name};

                fn main() i32 {{
                  printInt({name}.value());
                  printStr("\\n");
                  0i32
                }}
                """)
            write(pkgs / name / "tests" / "show.out", "1\n")
        return pkgs

    def set_leaf(self, other: int, more: str = "") -> None:
        write(self.root / "libs" / "leaf" / "src" / "leaf.cone",
              self.LEAF.format(other=other, more=more))

    def test_each_library_is_compiled_once_for_the_folder(self):
        pkgs = self.folders()
        run = self.congo("test", cwd=pkgs)
        self.assertIn("2 packages", run.stdout)
        names = compiled(run)
        for shared in ("libc", "core", "stdio", "leaf"):
            self.assertEqual(names.count(shared), 1, f"{shared}: {names}")
        # The packages under test are built where they are, as ever
        self.assertEqual(sorted(n for n in names if n in ("one", "two")), ["one", "two"])
        for name in ("one", "two"):
            self.assertTrue((pkgs / name / "build" / "debug" / f"{name}{congo.OBJ_EXT}").is_file())
            self.assertFalse((pkgs / name / "build" / "debug" / f"leaf{congo.OBJ_EXT}").exists())
        self.assertTrue((pkgs / ".congo-shared").is_dir())
        # A second run compiles nothing
        self.assertEqual(compiled(self.congo("test", cwd=pkgs)), [])
        # A package tested alone is not changed: it compiles all it imports into
        # its own build/debug, and leaves no shared folder
        run = self.congo("test", cwd=pkgs / "one")
        self.assertEqual(compiled(run).count("leaf"), 1)
        self.assertTrue((pkgs / "one" / "build" / "debug" / f"leaf{congo.OBJ_EXT}").is_file())

    def test_a_define_gives_the_library_its_own_build(self):
        pkgs = self.folders()
        self.congo("test", cwd=pkgs)
        # -D N=5 reaches the shared leaf: its value is 5, and the tests, whose
        # expected output is 1, fail on it; leaf is compiled again, once
        run = self.congo("test", "-D", "N=5", cwd=pkgs, ok=False)
        self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
        self.assertEqual(compiled(run).count("leaf"), 1, compiled(run))
        self.assertEqual(run.stdout.count("test show ... FAILED"), 2, run.stdout)
        # With the define on, the expected output of 5 passes; this is the proof
        # that the define took effect in the shared build
        for name in ("one", "two"):
            write(pkgs / name / "tests" / "show.out", "5\n")
        run = self.congo("test", "-D", "N=5", cwd=pkgs)
        self.assertEqual(run.stdout.count("test show ... ok"), 2, run.stdout)
        # And back: without it, a library built for N=5 is not what is linked
        run = self.congo("test", cwd=pkgs, ok=False)
        self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
        self.assertEqual(run.stdout.count("test show ... FAILED"), 2, run.stdout)

    def test_a_changed_source_rebuilds_the_library_once(self):
        pkgs = self.folders()
        self.congo("test", cwd=pkgs)
        self.set_leaf(1, "// another version\n")
        run = self.congo("test", cwd=pkgs)
        self.assertEqual(compiled(run).count("leaf"), 1, compiled(run))
        self.assertEqual(compiled(run).count("core"), 0, compiled(run))
        self.set_leaf(2)
        for name in ("one", "two"):
            write(pkgs / name / "tests" / "show.out", "2\n")
        run = self.congo("test", cwd=pkgs)
        self.assertEqual(compiled(run).count("leaf"), 1, compiled(run))
        self.assertEqual(run.stdout.count("test show ... ok"), 2, run.stdout)

    def test_a_library_that_does_not_compile_is_reported_once(self):
        pkgs = self.folders(more="pub fn broken() i64 { nosuchthing }\n")
        run = self.congo("test", cwd=pkgs, ok=False)
        self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
        text = run.stdout + run.stderr
        self.assertEqual(text.count("Error 1019"), 1, text)
        self.assertIn("failed earlier in this run", text)
        self.assertEqual(compiled(run).count("leaf"), 1, compiled(run))
        for name in ("one", "two"):
            self.assertIn(f"{name}: the package does not build", text)
        # Mended, the next run builds it and passes
        self.set_leaf(1)
        run = self.congo("test", cwd=pkgs)
        self.assertEqual(run.stdout.count("test show ... ok"), 2, run.stdout)


@unittest.skipUnless(IS_WINDOWS, "vcvars64.bat is Visual Studio's, on Windows")
class MsvcEnvironmentCache(unittest.TestCase):
    """What vcvars64.bat sets, captured once into <Congo home>/msvc-env.json
    and applied to each link's environment with no batch file run; captured
    again for a Visual Studio update, a folder gone, no link.exe, a link that
    fails the way a stale environment does, and --no-cache."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name).resolve()
        self.home = self.root / "home"
        self.saved = os.environ.get("CONGO_HOME")
        os.environ["CONGO_HOME"] = str(self.home)
        # The real vcvars64.bat takes minutes on a loaded machine: these tests
        # are about the cache, so the limit is the loose one (the timeout tests
        # set their own)
        self.saved_limit = os.environ.get("CONGO_VCVARS_TIMEOUT")
        os.environ["CONGO_VCVARS_TIMEOUT"] = "900"
        self.runs = 0
        real = congo.Linker.run_vcvars

        def counted(base, vcvars=None):
            self.runs += 1
            return real(base, vcvars)

        self.real = real
        congo.Linker.run_vcvars = staticmethod(counted)

    def tearDown(self):
        congo.Linker.run_vcvars = staticmethod(self.real)
        congo.USE_CACHE[0] = True
        if self.saved_limit is None:
            os.environ.pop("CONGO_VCVARS_TIMEOUT", None)
        else:
            os.environ["CONGO_VCVARS_TIMEOUT"] = self.saved_limit
        if self.saved is None:
            os.environ.pop("CONGO_HOME", None)
        else:
            os.environ["CONGO_HOME"] = self.saved
        self.tmp.cleanup()

    def test_a_template_keeps_the_environment_around_it(self):
        templates = {"LIB": "A;B;<congo:base>", "PATH": "V;<congo:base>;W", "VSCMD_VER": "17"}
        env = congo.MsvcEnvironment.apply(templates, {"Lib": r"C:\sdl3", "Path": "P", "X": "1"})
        # In the base's spelling of each name, which Windows does not tell apart
        self.assertEqual(env, {"Lib": r"A;B;C:\sdl3", "Path": "V;P;W", "X": "1",
                               "VSCMD_VER": "17"})
        self.assertEqual(congo.MsvcEnvironment.apply(templates, {"Path": "P"})["LIB"], "A;B")

    def test_the_key_follows_visual_studio(self):
        install = self.root / "VS"
        build = install / "VC" / "Auxiliary" / "Build"
        write(build / "vcvars64.bat", '@call "%~dp0vcvarsall.bat" x64 %*\n')
        write(build / "vcvarsall.bat", "@rem vcvarsall\n")
        write(build / "Microsoft.VCToolsVersion.default.txt", "14.42.34433\n")
        write(install / "Common7" / "Tools" / "VsDevCmd.bat", "@rem VsDevCmd\n")
        vcvars = str(build / "vcvars64.bat")
        key = congo.MsvcEnvironment.key
        first = key(vcvars)
        self.assertEqual(key(vcvars), first)
        # An update of the tools, or of any batch file that sets them
        for file, text in (("Microsoft.VCToolsVersion.default.txt", "14.44.35207\n"),
                           ("vcvarsall.bat", "@rem vcvarsall, updated\n"),
                           ("vcvars64.bat", '@call "%~dp0vcvarsall.bat" x64 %* \n')):
            before = key(vcvars)
            write(build / file, text)
            self.assertNotEqual(key(vcvars), before, file)
        before = key(vcvars)
        write(install / "Common7" / "Tools" / "VsDevCmd.bat", "@rem VsDevCmd, updated\n")
        self.assertNotEqual(key(vcvars), before)
        # Another installation, the same files
        other = self.root / "VS2"
        shutil.copytree(install, other)
        self.assertNotEqual(key(str(other / "VC" / "Auxiliary" / "Build" / "vcvars64.bat")),
                            key(vcvars))

    def linker(self, **base) -> congo.Linker:
        return congo.Linker(congo.conestd_path(congo.REPO_CONEC), {**clean_environment(), **base})

    def made(self) -> tuple[int, bool]:
        """A Linker made: how many runs of vcvars64.bat there have been since
        the test began, and whether its environment came from the cache."""
        linker = self.linker()
        return self.runs, linker.cached

    def edit(self, change) -> None:
        file = congo.MsvcEnvironment.path()
        data = json.loads(file.read_text(encoding="utf-8"))
        change(data)
        file.write_text(json.dumps(data), encoding="utf-8")

    def test_cone_vcvars_nocache_captures_again(self):
        self.assertEqual(self.made(), (1, False))
        self.assertEqual(self.made(), (1, True))
        os.environ["CONE_VCVARS_NOCACHE"] = "1"
        try:
            self.assertEqual(self.made(), (2, False))
        finally:
            del os.environ["CONE_VCVARS_NOCACHE"]
        self.assertEqual(self.made(), (2, True))

    def test_a_hung_vcvars_run_fails_at_the_limit(self):
        bat = self.root / "vcvars64.bat"
        bat.write_text("@echo off\r\nping -n 60 127.0.0.1 >nul\r\n", encoding="utf-8")
        before = os.environ.get("CONGO_VCVARS_TIMEOUT")
        os.environ["CONGO_VCVARS_TIMEOUT"] = "2"
        try:
            started = time.monotonic()
            with self.assertRaises(congo.CongoError) as caught:
                self.real(dict(os.environ), str(bat))
            self.assertIn("CONGO_VCVARS_TIMEOUT", str(caught.exception))
            self.assertLess(time.monotonic() - started, 40)
        finally:
            if before is None:
                del os.environ["CONGO_VCVARS_TIMEOUT"]
            else:
                os.environ["CONGO_VCVARS_TIMEOUT"] = before

    def test_the_environment_is_captured_once_and_captured_again_when_stale(self):
        first = self.linker()
        self.assertEqual((self.runs, first.cached), (1, False))
        self.assertTrue(congo.MsvcEnvironment.path().is_file())
        self.assertTrue(first.tool.lower().endswith("link.exe"))
        # Kept: no run, and what the environment lists kept behind Visual
        # Studio's folders, as a run would keep it
        again = self.linker(LIB=r"C:\mine")
        self.assertEqual((self.runs, again.cached), (1, True))
        self.assertEqual(again.tool, first.tool)
        lib = congo.env_value(again.env, "LIB")
        self.assertTrue(lib.endswith(r";C:\mine"), lib)
        self.assertEqual(lib[:-len(r";C:\mine")], congo.env_value(first.env, "LIB"))
        self.assertEqual(congo.env_value(again.env, "VSCMD_ARG_TGT_ARCH"), "x64")
        # Another key, as a Visual Studio update makes: captured again
        self.edit(lambda data: data.update(key="0" * 64))
        self.assertEqual(self.made(), (2, False))
        self.assertEqual(self.linker().cached, True)
        # A folder LIB names is gone: captured again
        self.edit(lambda data: data["variables"].update(
            LIB=r"C:\congo-no-such-folder;" + data["variables"]["LIB"]))
        self.assertEqual(self.made(), (3, False))
        # No link.exe in it: captured again, once
        self.edit(lambda data: data["variables"].update(PATH="<congo:base>"))
        recaught = self.linker()
        self.assertEqual((self.runs, recaught.cached, recaught.recaptured), (4, True, True))
        self.assertTrue(recaught.tool.lower().endswith("link.exe"))
        self.assertEqual(self.linker().cached, True)
        # --no-cache: captured again
        congo.USE_CACHE[0] = False
        self.assertEqual(self.made(), (5, False))

    def test_a_link_that_fails_for_the_environment_captures_it_again(self):
        env = {**clean_environment(), "CONGO_HOME": str(self.home)}

        def run(pkg: Path, ok: bool = True) -> subprocess.CompletedProcess:
            done = subprocess.run([*CONGO, "run"], cwd=pkg, env=env, capture_output=True,
                                  text=True)
            if ok:
                self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            return done

        hello = self.root / "hello"
        write(hello / "congo.toml",
              '[package]\nname = "hello"\nversion = "0.1.0"\noutput = "executable"\n')
        write(hello / "src" / "hello.cone", """
            mod hello;

            import stdio;

            fn main() i32 {
              stdio.print <- "hello\\n";
              0i32
            }
            """)
        file = congo.MsvcEnvironment.path()
        self.assertIn("hello\n", run(hello).stdout)
        self.assertTrue(file.is_file())
        stamp = file.stat().st_mtime_ns
        self.assertIn("hello\n", run(hello).stdout)
        self.assertEqual(file.stat().st_mtime_ns, stamp, "captured again with nothing stale")
        # LIB without Visual Studio's and the SDK's folders: link.exe cannot
        # open the C runtime's libraries, which no package names, so the
        # environment is captured again and the link done again
        self.edit(lambda data: data["variables"].update(LIB="<congo:base>"))
        self.assertIn("hello\n", run(hello).stdout)
        self.assertIn(r"\lib\x64", json.loads(file.read_text())["variables"]["LIB"])
        # A library a package names missing is the build's own fault: no
        # capture, and the link's error
        stamp = file.stat().st_mtime_ns
        needy = self.root / "needy"
        write(needy / "congo.toml",
              '[package]\nname = "needy"\nversion = "0.1.0"\noutput = "executable"\n\n'
              '[link]\nlibraries = ["congonosuchlib"]\n')
        write(needy / "src" / "needy.cone", "mod needy;\n\nfn main() i32 {\n  0i32\n}\n")
        failed = run(needy, ok=False)
        self.assertEqual(failed.returncode, 1)
        self.assertIn("congonosuchlib.lib", failed.stderr)
        self.assertNotIn("linked twice", failed.stderr)
        self.assertEqual(file.stat().st_mtime_ns, stamp)


# The Cone Congo, built here once, for the classes below. The default run of
# this file drives congo.py alone, so a Cone Congo that lost a feature of
# congo.py (the build cache, the kept Visual Studio environment, the skipped
# test), or no longer compiled (A5 and A6, 7 Oct), went unseen until someone
# ran the whole file with CONGO_EXE set: these classes build it and run it
# over the scenarios where it once fell behind. Set CONGO_EXE and they stand
# aside: every scenario of the file already drives the Cone Congo then.
_CONE_CONGO: list[Path] = []


def built_cone_congo() -> Path:
    """A congo.exe built by congo.py from tools/congo, once per process, in a
    temporary folder. A build that fails is an error: it is the thing under test."""
    if CONGO_EXE:
        raise unittest.SkipTest("CONGO_EXE drives every scenario against the Cone Congo")
    if not IS_WINDOWS:
        raise unittest.SkipTest("the Cone Congo links on Windows only, for now")
    if not congo.REPO_CONEC.is_file():
        raise unittest.SkipTest(f"no conec at {congo.REPO_CONEC}: python test/run.py --build")
    if not _CONE_CONGO:
        # Built from a copy of the package in a folder of this process's own
        # (row 1489): tools/congo/build/debug is shared by every run in this
        # worktree, so two runs at once, or a run beside someone's own
        # 'congo build', would write the same congo.exe and .old. The folder
        # sits in the git-ignored build/ of the repository, not in %TEMP%,
        # because the Cone Congo finds its repository (conec, packages/)
        # above its own executable.
        (congo.REPO / "build").mkdir(exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="congo-cone-congo-", dir=congo.REPO / "build")).resolve()
        atexit.register(shutil.rmtree, work, ignore_errors=True)
        shutil.copyfile(HERE / "congo.toml", work / "congo.toml")
        shutil.copytree(HERE / "src", work / "src")
        built = subprocess.run([sys.executable, str(HERE / "congo.py"), "build"], cwd=work,
                               capture_output=True, text=True)
        if built.returncode != 0:
            raise AssertionError(f"the Cone Congo does not build:\n{built.stdout}{built.stderr}")
        _CONE_CONGO.append(work / "build" / "debug" / "congo.exe")
    exe = _CONE_CONGO[0]
    assert exe.is_file(), f"congo.py build wrote no {exe}"
    return exe


class ConeCongoParity(unittest.TestCase):
    """The Cone Congo run where it fell behind congo.py (Bug 3, 30 Oct 2026):
    the build cache (a second build compiles nothing, and a changed input
    compiles what reads it), the cache of a test program, and a test that
    skips itself (status 77). The scenarios are those of BuildCache and
    Testing, driven through the Cone Congo."""

    @classmethod
    def setUpClass(cls):
        global CONGO
        exe = built_cone_congo()
        cls.saved = CONGO
        CONGO = [str(exe)]

    @classmethod
    def tearDownClass(cls):
        global CONGO
        CONGO = cls.saved

    setUp = Scenarios.setUp
    tearDown = Scenarios.tearDown
    congo = Scenarios.congo
    program_output = Scenarios.program_output
    registry = Scenarios.registry
    LEAF = BuildCache.LEAF
    ALL = BuildCache.ALL
    chain = BuildCache.chain
    set_leaf = BuildCache.set_leaf
    set_app = BuildCache.set_app
    run_app = BuildCache.run_app
    test_only_what_reads_a_change_is_compiled_again = (
        BuildCache.test_only_what_reads_a_change_is_compiled_again)
    test_a_test_program_is_compiled_only_when_it_changes = (
        BuildCache.test_a_test_program_is_compiled_only_when_it_changes)
    test_a_test_that_skips_itself = Testing.test_a_test_that_skips_itself
    counter = Testing.counter
    test_clean_passed_deletes_what_passed_and_keeps_what_failed = (
        Testing.test_clean_passed_deletes_what_passed_and_keeps_what_failed)


@unittest.skipUnless(IS_WINDOWS, "vcvars64.bat is Visual Studio's, on Windows")
class ConeCongoMsvcEnvironment(unittest.TestCase):
    """The Cone Congo keeps the environment vcvars64.bat sets in the Congo home
    (msvc-env.json, the file congo.py writes), and captures it again for a
    link that fails the way a stale environment makes one fail."""

    @classmethod
    def setUpClass(cls):
        global CONGO
        exe = built_cone_congo()
        cls.saved = CONGO
        CONGO = [str(exe)]

    @classmethod
    def tearDownClass(cls):
        global CONGO
        CONGO = cls.saved

    setUp = MsvcEnvironmentCache.setUp
    tearDown = MsvcEnvironmentCache.tearDown
    edit = MsvcEnvironmentCache.edit
    test_a_link_that_fails_for_the_environment_captures_it_again = (
        MsvcEnvironmentCache.test_a_link_that_fails_for_the_environment_captures_it_again)

    def test_the_time_limit_and_the_no_cache_switch(self):
        hello = self.root / "hello"
        write(hello / "congo.toml",
              '[package]\nname = "hello"\nversion = "0.1.0"\noutput = "executable"\n')
        write(hello / "src" / "hello.cone", """
            mod hello;

            import stdio;

            fn main() i32 {
              stdio.print <- "hello\\n";
              0i32
            }
            """)
        env = {**clean_environment(), "CONGO_HOME": str(self.home)}

        def run(**more) -> subprocess.CompletedProcess:
            return subprocess.run([*CONGO, "run"], cwd=hello, env={**env, **more},
                                  capture_output=True, text=True)

        file = congo.MsvcEnvironment.path()
        # No file, and a one-second limit: the real call (seconds long) is
        # stopped and says so, and nothing is kept
        stopped = run(CONGO_VCVARS_TIMEOUT="1")
        self.assertNotEqual(stopped.returncode, 0, stopped.stdout + stopped.stderr)
        self.assertIn("CONGO_VCVARS_TIMEOUT", stopped.stdout + stopped.stderr)
        self.assertFalse(file.is_file())
        # Captured once, read the next time (the file is not written again)
        done = run()
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        stamp = file.stat().st_mtime_ns
        self.assertEqual(run().returncode, 0)
        self.assertEqual(file.stat().st_mtime_ns, stamp)
        # CONE_VCVARS_NOCACHE=1: captured again
        self.assertEqual(run(CONE_VCVARS_NOCACHE="1").returncode, 0)
        self.assertNotEqual(file.stat().st_mtime_ns, stamp)


@unittest.skipUnless(shutil.which("git"), "Congo fetches packages with git")
class IndexRegistries(unittest.TestCase):
    """A package fetched by name from an index registry: a git repository of one
    TOML file per package, each naming a repository, a commit and a folder. No
    network: the index and the source repositories are bare repositories on this
    disk, reached by file:// URLs."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name).resolve()
        # Hermetic git: no user or system config (credential helpers, autocrlf), and an
        # author for the commits Congo and the tests make
        (self.root / "gitconfig").write_text("")
        self.env = dict(os.environ, CONGO_HOME=str(self.root / "home"),
                        GIT_CONFIG_GLOBAL=str(self.root / "gitconfig"), GIT_CONFIG_NOSYSTEM="1",
                        GIT_AUTHOR_NAME="T", GIT_AUTHOR_EMAIL="t@example.com",
                        GIT_COMMITTER_NAME="T", GIT_COMMITTER_EMAIL="t@example.com")
        self.env.pop("CONEC", None)

    def tearDown(self):
        self.tmp.cleanup()

    congo = Scenarios.congo
    program_output = Scenarios.program_output

    def git(self, *args: str, cwd: Path) -> str:
        run = subprocess.run(["git", *args], cwd=cwd, env=self.env, capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, f"git {' '.join(args)}: {run.stderr}")
        return run.stdout.strip()

    def repo(self, name: str) -> tuple[Path, str]:
        """A working repository and its bare origin: (the working folder, the
        origin's file:// URL)."""
        bare = self.root / "origins" / f"{name}.git"
        bare.mkdir(parents=True)
        self.git("init", "--quiet", "--bare", "-b", "main", cwd=bare)
        work = self.root / "work" / name
        work.mkdir(parents=True)
        self.git("init", "--quiet", "-b", "main", cwd=work)
        self.git("remote", "add", "origin", bare.as_uri(), cwd=work)
        return work, bare.as_uri()

    def commit(self, work: Path, message: str) -> str:
        """Commit everything, push it, and answer the commit's hash."""
        self.git("add", "-A", cwd=work)
        self.git("commit", "--quiet", "-m", message, cwd=work)
        self.git("push", "--quiet", "origin", "HEAD:main", cwd=work)
        return self.git("rev-parse", "HEAD", cwd=work)

    def library(self, folder: Path, name: str, body: str, imports: str = "") -> None:
        write(folder / "congo.toml",
              f'[package]\nname = "{name}"\nversion = "0.1.0"\noutput = "library"\n')
        write(folder / "src" / f"{name}.cone", f"mod {name};\n\n{imports}\n{body}\n")

    def answer(self, value: int) -> str:
        return f"pub fn answer() i64 {{\n  {value}i64\n}}\n"

    def index(self, name: str = "index") -> tuple[Path, str]:
        work, url = self.repo(name)
        write(work / "README", "an index\n")
        self.commit(work, "start")
        return work, url

    def entry(self, index: Path, name: str, url: str, commit: str, path: str = "") -> None:
        write(index / f"{name}.toml", congo.index_entry_text(name, url, commit, path))

    def config(self, folders: list[Path] = (), indexes: list[str] = ()) -> None:
        listed = ", ".join(f'"{f.as_posix()}"' for f in folders)
        urls = ", ".join(f'"{u}"' for u in indexes)
        write(self.root / "home" / "config.toml",
              f"[registry]\nfolders = [{listed}]\nindexes = [{urls}]\n")

    def app(self, *names: str) -> Path:
        imports = "".join(f"import {n};\n" for n in names)
        prints = "".join(f'  stdio.print <- {n}.answer();\n  stdio.print <- "\\n";\n' for n in names)
        write(self.root / "app.cone", f"mod app;\n\nimport stdio;\n{imports}\n"
                                      f"fn main() i32 {{\n{prints}  0i32\n}}\n")
        return self.root / "app.cone"

    def test_a_package_is_fetched_by_name_at_its_pinned_commit(self):
        # Two packages in one repository, in folders, and a third at another's root
        src, src_url = self.repo("src")
        self.library(src / "pkgs" / "alpha", "alpha", self.answer(11))
        self.library(src / "pkgs" / "beta", "beta", self.answer(22))
        first = self.commit(src, "first")
        solo, solo_url = self.repo("solo")
        self.library(solo, "gamma", self.answer(33))
        gamma = self.commit(solo, "gamma")
        index, index_url = self.index()
        self.entry(index, "alpha", src_url, first, "pkgs/alpha")
        self.entry(index, "beta", src_url, first, "pkgs/beta")
        self.entry(index, "gamma", solo_url, gamma)
        self.commit(index, "entries")
        self.config(indexes=[index_url])
        self.app("alpha", "beta", "gamma")
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "11\n22\n33\n")
        compiled = [line.split()[1] for line in run.stdout.splitlines()
                    if line.strip().startswith("Compiling")]
        self.assertEqual(compiled, ["libc", "core", "stdio", "alpha", "beta", "gamma", "app"])
        # The registry was cloned once, and alpha and beta share one checkout of src
        self.assertEqual(run.stdout.count("Updating registry"), 1)
        self.assertEqual(len(re.findall(r"Downloading ", run.stdout)), 2)
        checkouts = sorted(p.parent.parent.name[:3]
                           for p in (self.root / "home" / "src").glob("*/*/.git"))
        self.assertEqual(checkouts, ["sol", "src"])
        self.assertTrue((self.root / "home" / "src" / congo.url_slug(src_url) / first).is_dir())
        # A second run looks at the index again, for its pins, and fetches nothing
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "11\n22\n33\n")
        self.assertNotIn("Downloading", run.stdout)
        self.assertNotIn("Updating registry", run.stdout)

    def test_a_fetch_clears_what_an_earlier_one_left_read_only(self):
        # A stale '<commit>.partial' and a stale clone, each holding a read-only file in a
        # read-only subfolder (as git's pack files are on Windows): the fetch removes both,
        # with package fs only. Nothing stale at all is success too (the other fetch tests).
        src, src_url = self.repo("src")
        self.library(src, "alpha", self.answer(11))
        first = self.commit(src, "first")
        index, index_url = self.index()
        self.entry(index, "alpha", src_url, first)
        self.commit(index, "entry")
        self.config(indexes=[index_url])
        self.app("alpha")
        repo_dir = self.root / "home" / "src" / congo.url_slug(src_url)
        stale = [repo_dir / f"{first}.partial", repo_dir / first]
        for folder in stale:
            deep = folder / "objects" / "pack"
            deep.mkdir(parents=True)
            (deep / "pack-1.idx").write_text("stale")
            os.chmod(deep / "pack-1.idx", 0o444)
            os.chmod(deep, 0o555)
            os.chmod(folder / "objects", 0o555)
        try:
            run = self.congo("run", "app.cone", cwd=self.root)
            self.assertEqual(self.program_output(run), "11\n")
            self.assertFalse((repo_dir / first / "objects").exists())
            self.assertFalse((repo_dir / f"{first}.partial").exists())
        finally:
            for folder in stale:
                for path in [folder / "objects", folder / "objects" / "pack"]:
                    if path.exists():
                        os.chmod(path, 0o700)

    def test_a_push_to_the_source_changes_nothing_until_publish_moves_the_pin(self):
        src, src_url = self.repo("src")
        self.library(src, "alpha", self.answer(11))
        first = self.commit(src, "first")
        index, index_url = self.index()
        self.entry(index, "alpha", src_url, first)
        self.commit(index, "entry")
        self.config(indexes=[index_url])
        self.app("alpha")
        self.assertEqual(self.program_output(self.congo("run", "app.cone", cwd=self.root)), "11\n")
        # The author changes the package and pushes: consumers still build the pinned commit
        write(src / "src" / "alpha.cone", "mod alpha;\n\n" + self.answer(99))
        second = self.commit(src, "second")
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "11\n")
        self.assertNotIn("Downloading", run.stdout)
        # 'congo publish', run in the package's own repository, moves the pin
        run = self.congo("publish", cwd=src)
        self.assertIn(f"alpha at {second[:10]}", run.stdout)
        cache = self.root / "home" / "registry" / congo.url_slug(index_url)
        self.assertEqual(self.git("show", "HEAD:alpha.toml", cwd=cache).splitlines()[2],
                         f'commit = "{second}"')
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "99\n")
        self.assertIn("Downloading alpha", run.stdout)
        # Publishing again moves nothing
        self.assertIn("Unchanged", self.congo("publish", cwd=src).stdout)
        # The index repository itself holds the new pin, whoever clones it
        fresh = self.root / "fresh"
        self.git("clone", "--quiet", index_url, str(fresh), cwd=self.root)
        self.assertEqual(congo.tomllib.loads((fresh / "alpha.toml").read_text())["commit"], second)

    def test_a_fetched_package_imports_another_by_name(self):
        src, src_url = self.repo("src")
        self.library(src / "a", "alpha", "pub fn answer() i64 {\n  beta.answer() + 1i64\n}\n",
                     imports="import beta;\n")
        self.library(src / "b", "beta", self.answer(40))
        commit = self.commit(src, "both")
        index, index_url = self.index()
        self.entry(index, "alpha", src_url, commit, "a")
        self.entry(index, "beta", src_url, commit, "b")
        self.commit(index, "entries")
        self.config(indexes=[index_url])
        self.app("alpha")
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "41\n")

    def test_a_folder_registry_is_searched_before_an_index_and_an_index_before_the_next(self):
        src, src_url = self.repo("src")
        self.library(src / "a", "alpha", self.answer(1))
        self.library(src / "b", "beta", self.answer(2))
        self.library(src / "c", "gamma", self.answer(3))
        self.library(src / "other", "gamma", self.answer(30))
        commit = self.commit(src, "all")
        first, first_url = self.index("first")
        second, second_url = self.index("second")
        self.entry(first, "beta", src_url, commit, "b")
        self.entry(first, "gamma", src_url, commit, "c")
        self.entry(second, "alpha", src_url, commit, "a")
        self.entry(second, "gamma", src_url, commit, "other")
        self.commit(first, "entries")
        self.commit(second, "entries")
        local = self.root / "local"
        self.library(local / "beta", "beta", self.answer(200))
        self.config(folders=[local], indexes=[first_url, second_url])
        self.app("alpha", "beta", "gamma")
        run = self.congo("run", "app.cone", cwd=self.root)
        # alpha only the second index has; beta the local folder wins; gamma the first index wins
        self.assertEqual(self.program_output(run), "1\n200\n3\n")

    def test_a_name_no_registry_has(self):
        index, index_url = self.index()
        self.config(indexes=[index_url])
        self.app("nosuch")
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertEqual(run.returncode, 1)
        self.assertIn("import nosuch: no package named 'nosuch' in the registries searched:",
                      run.stderr)
        self.assertIn(index_url, run.stderr)

    def test_an_unusable_entry_or_source_is_refused(self):
        src, src_url = self.repo("src")
        self.library(src, "alpha", self.answer(11))
        commit = self.commit(src, "first")
        index, index_url = self.index()
        self.config(indexes=[index_url])
        self.app("alpha")
        cases = {
            "commit must be a full commit hash": ("alpha", src_url, "main", ""),
            "names the package 'other'": ("other", src_url, commit, ""),
            "not an option or a transport helper": ("alpha", "ext::sh -c true", commit, ""),
            "path must be a folder inside the repository": ("alpha", src_url, commit, "../x"),
            "has no congo.toml in 'nowhere'": ("alpha", src_url, commit, "nowhere"),
            "is the commit in that repository?": ("alpha", src_url, "0" * 40, ""),
        }
        for message, (name, url, pin, path) in cases.items():
            write(index / "alpha.toml", congo.index_entry_text(name, url, pin, path))
            self.commit(index, message)
            run = self.congo("run", "app.cone", cwd=self.root, ok=False)
            self.assertEqual(run.returncode, 1, message)
            self.assertIn(message, run.stderr)
        # A stray key is its own error
        write(index / "alpha.toml", congo.index_entry_text("alpha", src_url, commit, "")
              + 'version = "1"\n')
        self.commit(index, "stray key")
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertIn("'version' is not an index key", run.stderr)

    def test_an_index_that_cannot_be_reached_falls_back_to_the_copy_fetched_before(self):
        src, src_url = self.repo("src")
        self.library(src, "alpha", self.answer(11))
        commit = self.commit(src, "first")
        index, index_url = self.index()
        self.entry(index, "alpha", src_url, commit)
        self.commit(index, "entry")
        self.config(indexes=[index_url])
        self.app("alpha")
        self.congo("run", "app.cone", cwd=self.root)
        # The index is gone: its copy from before is used, and so is the fetched source
        congo.remove_tree(self.root / "origins" / "index.git")
        congo.remove_tree(self.root / "origins" / "src.git")
        run = self.congo("run", "app.cone", cwd=self.root)
        self.assertEqual(self.program_output(run), "11\n")
        self.assertIn("warning: cannot update the registry", run.stderr)

    def test_publish_refuses_what_a_consumer_could_not_fetch(self):
        src, src_url = self.repo("src")
        self.library(src, "alpha", self.answer(11))
        self.git("add", "-A", cwd=src)
        self.git("commit", "--quiet", "-m", "local only", cwd=src)
        index, index_url = self.index()
        # No index configured
        run = self.congo("publish", cwd=src, ok=False)
        self.assertIn("no index registry to publish to", run.stderr)
        self.config(indexes=[index_url])
        # A commit that is not pushed
        run = self.congo("publish", cwd=src, ok=False)
        self.assertIn("is on no remote branch", run.stderr)
        self.git("push", "--quiet", "origin", "HEAD:main", cwd=src)
        # Changes not committed
        write(src / "src" / "alpha.cone", "mod alpha;\n\n" + self.answer(12))
        run = self.congo("publish", cwd=src, ok=False)
        self.assertIn("has changes that are not committed", run.stderr)
        # --registry names the index when the config lists none
        self.git("checkout", "--quiet", "--", ".", cwd=src)
        self.config()
        run = self.congo("publish", "--registry", index_url, cwd=src)
        self.assertIn("Published", run.stdout)
        # Outside any git repository
        loose = self.root / "loose"
        self.library(loose, "delta", self.answer(1))
        run = self.congo("publish", "--registry", index_url, cwd=loose, ok=False)
        self.assertIn("is not in a git repository", run.stderr)

    def test_publish_records_the_folder_of_a_package_inside_a_repository(self):
        src, src_url = self.repo("src")
        self.library(src / "pkgs" / "alpha", "alpha", self.answer(11))
        commit = self.commit(src, "first")
        index, index_url = self.index()
        self.config(indexes=[index_url])
        self.congo("publish", cwd=src / "pkgs" / "alpha")
        fresh = self.root / "fresh"
        self.git("clone", "--quiet", index_url, str(fresh), cwd=self.root)
        self.assertEqual((fresh / "alpha.toml").read_text(),
                         congo.index_entry_text("alpha", src_url, commit, "pkgs/alpha"))
        self.app("alpha")
        self.assertEqual(self.program_output(self.congo("run", "app.cone", cwd=self.root)), "11\n")

    def test_a_registry_key_that_is_not_a_table_is_refused(self):
        write(self.root / "home" / "config.toml", "registry = 1\n")
        self.app("nosuch")
        run = self.congo("run", "app.cone", cwd=self.root, ok=False)
        self.assertEqual(run.returncode, 1)
        self.assertIn("config.toml: [registry] must be a table, with folders and indexes", run.stderr)
        self.assertNotIn("Traceback", run.stderr)

    def test_an_empty_registry_option_names_no_index(self):
        # congo.py's `if args.registry` is false for "": the configured index is used,
        # and with none configured the refusal is the same as with no option
        src, src_url = self.repo("src")
        self.library(src, "alpha", self.answer(11))
        self.commit(src, "first")
        index, index_url = self.index()
        run = self.congo("publish", "--registry", "", cwd=src, ok=False)
        self.assertIn("no index registry to publish to", run.stderr)
        run = self.congo("publish", "--registry=", cwd=src, ok=False)
        self.assertIn("no index registry to publish to", run.stderr)
        self.config(indexes=[index_url])
        run = self.congo("publish", "--registry", "", cwd=src)
        self.assertIn("Published", run.stdout)
        # Once more with nothing changed
        run = self.congo("publish", cwd=src)
        self.assertIn("Unchanged", run.stdout)

    def test_more_unusable_entries_are_refused(self):
        src, src_url = self.repo("src")
        self.library(src, "alpha", self.answer(11))
        self.library(src / "pkgs" / "beta", "beta", self.answer(12))
        commit = self.commit(src, "first")
        index, index_url = self.index()
        self.config(indexes=[index_url])
        self.app("alpha")
        good = congo.index_entry_text("alpha", src_url, commit, "")
        cases = {
            "needs git, a string": f'name = "alpha"\ncommit = "{commit}"\n',
            "needs commit, a string": f'name = "alpha"\ngit = "{src_url}"\n',
            "needs name, a string": f'git = "{src_url}"\ncommit = "{commit}"\n',
            "path must be a string": good + "path = 5\n",
            "path must be a folder inside the repository": good + 'path = "."\n',
            "'extra' is not an index key": good + "[extra]\nx = 1\n",
            "is named 'beta', not 'alpha'": good + 'path = "pkgs/beta"\n',
        }
        for message, text in cases.items():
            write(index / "alpha.toml", text)
            self.commit(index, message)
            run = self.congo("run", "app.cone", cwd=self.root, ok=False)
            self.assertEqual(run.returncode, 1, message)
            self.assertIn(message, run.stderr)
        # A path written with a backslash is the same folder
        write(index / "beta.toml", congo.index_entry_text("beta", src_url, commit, "")
              + 'path = "pkgs\\\\beta"\n')
        self.commit(index, "backslash path")
        self.app("beta")
        self.assertEqual(self.program_output(self.congo("run", "app.cone", cwd=self.root)), "12\n")


# Run in place of 'congo update' to stop it half way through unpacking: it unpacks
# a few members, says so by writing a file, and waits there to be killed
HELD_UNPACK = """
import sys, tarfile, time, zipfile
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import congo
done = [0]
def held(owner):
    real = owner._extract_member
    def extract(self, *args, **kwargs):
        result = real(self, *args, **kwargs)
        done[0] += 1
        if done[0] == 4:
            Path(sys.argv[2]).write_text("held")
            time.sleep(120)
        return result
    owner._extract_member = extract
held(zipfile.ZipFile)
held(tarfile.TarFile)
sys.exit(congo.main(["update"]))
"""


@unittest.skipIf(CONGO_EXE, "the Cone Congo has no 'update' yet")
@unittest.skipIf(congo.HOST_OS == "macos", "no release has a macOS archive yet")
class CongoUpdate(unittest.TestCase):
    """'congo update' of an install made in a temporary folder, from a folder that
    stands in for the site, laid out as a publish lays it out: latest.json as
    `release.py stage` writes it, at the root, and the archives under
    downloads/<hash8>/. The releases are small stand-ins (this congo.py and a
    marker file saying which release it is); nothing is fetched from a network."""

    A, B, C = "a" * 40, "b" * 40, "c" * 40
    PLATFORM = "windows-x64" if IS_WINDOWS else "linux-x86_64"

    def setUp(self):
        sys.path.insert(0, str(HERE.parent / "release"))
        import release
        self.release = release
        self.root = Path(tempfile.mkdtemp(prefix="congo-update-")).resolve()
        self.addCleanup(shutil.rmtree, self.root, ignore_errors=True)
        self.site = self.root / "site"
        self.install = self.root / "Cone"
        self.make_tree(self.install, self.A, self.PLATFORM)
        self.env = {k: v for k, v in os.environ.items() if k != "CONE_UPDATE_URL"}
        self.env.update(CONE_UPDATE_URL=str(self.site), PYTHONDONTWRITEBYTECODE="1")

    def time_of(self, commit: str) -> str:
        """A commit's time here: A is the oldest, then B, then C."""
        return f"2026-11-{20 + 'abc'.index(commit[0])} 12:00:00 UTC"

    def make_tree(self, folder: Path, commit: str, platform: str) -> None:
        windows = platform == "windows-x64"
        files = {"VERSION": f"Cone, commit {commit}\ncommit time {self.time_of(commit)}\n"
                            f"platform {platform}\n",
                 f"bin/conec{'.exe' if windows else ''}": f"conec {commit[:8]}\n",
                 f"bin/congo{'.cmd' if windows else ''}": "congo\n",
                 "marker.txt": commit[:8]}
        if windows:
            files["python/python.exe"] = "python\n"
        for name, text in files.items():
            path = folder / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(text.encode())
        (folder / "tools" / "congo").mkdir(parents=True)
        shutil.copy2(HERE / "congo.py", folder / "tools" / "congo" / "congo.py")

    def publish(self, commit: str) -> Path:
        """Stage and publish a release of `commit`; this system's archive."""
        h8 = commit[:8]
        out = self.root / "out"
        (out / h8).mkdir(parents=True)
        archives = {"windows-x64": out / h8 / f"cone-{h8}-windows-x64.zip",
                    "linux-x86_64": out / h8 / f"cone-{h8}-linux-x86_64.tar.gz"}
        for platform, archive in archives.items():
            tree = self.root / "build" / h8 / platform / "cone"
            self.make_tree(tree, commit, platform)
            if archive.suffix == ".zip":
                self.release.make_zip(tree, archive, 0)
            else:
                self.release.make_tar_gz(tree, archive, 0, {"bin/conec", "bin/congo"})
        staged = subprocess.run([sys.executable, str(HERE.parent / "release" / "release.py"), "stage",
                                 "--full-hash", commit, "--out", str(out)], capture_output=True, text=True)
        self.assertEqual(staged.returncode, 0, staged.stderr)
        downloads = self.site / "downloads" / h8
        shutil.copytree(out / h8, downloads, dirs_exist_ok=True)
        shutil.copy2(out / h8 / "latest.json", self.site / "latest.json")
        return downloads / archives[self.PLATFORM].name

    def update(self, *args: str, ok: bool = True) -> subprocess.CompletedProcess:
        run = subprocess.run([sys.executable, str(self.install / "tools" / "congo" / "congo.py"),
                              "update", *args], cwd=self.root, env=self.env, capture_output=True,
                             encoding="utf-8", timeout=120)
        self.assertEqual(run.returncode, 0 if ok else 1, run.stdout + run.stderr)
        return run

    def contents(self, folder: Path) -> dict[str, bytes]:
        return {p.relative_to(folder).as_posix(): p.read_bytes()
                for p in sorted(folder.rglob("*")) if p.is_file()}

    def marker(self, folder: Path) -> str:
        return (folder / "marker.txt").read_text()

    def names(self) -> set[str]:
        """What stands beside the install, the test's own folders aside."""
        return {p.name for p in self.root.iterdir()} - {"site", "out", "build"}

    def test_stage_names_the_newest_release(self):
        archive = self.publish(self.B)
        latest = json.loads((self.site / "latest.json").read_text(encoding="utf-8"))
        self.assertEqual(latest["commit"], self.B)
        self.assertEqual(latest["commit_time"], self.time_of(self.B))
        self.assertEqual(sorted(latest["archives"]), ["linux-x86_64", "windows-x64"])
        self.assertEqual(latest["archives"][self.PLATFORM],
                         {"file": archive.name, "sha256": hashlib.sha256(archive.read_bytes()).hexdigest()})

    def test_up_to_date(self):
        self.publish(self.A)
        before = self.contents(self.install)
        self.assertIn("Up to date Cone aaaaaaaa", self.update().stdout)
        self.assertIn("Up to date", self.update("--check").stdout)
        self.assertEqual(self.contents(self.install), before)
        self.assertEqual(self.names(), {"Cone", "Cone.lock"})

    def test_check_says_both_and_changes_nothing(self):
        self.publish(self.B)
        before = self.contents(self.install)
        said = self.update("--check").stdout
        self.assertIn("Installed Cone aaaaaaaa", said)
        self.assertIn("Newest Cone bbbbbbbb", said)
        self.assertIn("congo update installs it", said)
        self.assertEqual(self.contents(self.install), before)
        self.assertEqual(self.names(), {"Cone"})

    def test_an_update_is_applied_and_the_one_before_it_kept(self):
        first = self.contents(self.install)
        self.publish(self.B)
        self.assertIn("Cone aaaaaaaa to bbbbbbbb", self.update().stdout)
        self.assertEqual(self.marker(self.install), "bbbbbbbb")
        self.assertEqual(self.contents(self.root / "Cone.previous"), first)
        self.assertEqual(self.names(), {"Cone", "Cone.previous", "Cone.lock"})
        self.assertIn("Up to date", self.update().stdout)
        # one release is kept: the next update drops the first
        self.publish(self.C)
        self.update()
        self.assertEqual(self.marker(self.install), "cccccccc")
        self.assertEqual(self.marker(self.root / "Cone.previous"), "bbbbbbbb")
        self.assertEqual(self.names(), {"Cone", "Cone.previous", "Cone.lock"})

    def test_rollback_goes_back_one_release_and_again_returns(self):
        first = self.contents(self.install)
        self.publish(self.B)
        self.update()
        second = self.contents(self.install)
        shutil.rmtree(self.site)       # a rollback reads nothing from the site
        self.assertIn("Cone bbbbbbbb to aaaaaaaa", self.update("--rollback").stdout)
        self.assertEqual(self.contents(self.install), first)
        self.assertEqual(self.contents(self.root / "Cone.previous"), second)
        self.update("--rollback")
        self.assertEqual(self.contents(self.install), second)
        self.assertEqual(self.contents(self.root / "Cone.previous"), first)
        self.assertEqual(self.names(), {"Cone", "Cone.previous", "Cone.lock"})

    def test_an_older_release_is_refused_and_rollback_still_goes_back(self):
        self.publish(self.C)
        self.update()
        self.publish(self.B)       # the site now names a release older than the installed one
        before = self.contents(self.install)
        self.assertIn("is older than the installed cccccccc", self.update("--check").stdout)
        run = self.update(ok=False)
        self.assertIn("bbbbbbbb of 2026-11-21 12:00:00 UTC, is older than the installed cccccccc", run.stderr)
        self.assertNotIn("Downloading", run.stdout)
        self.assertEqual(self.contents(self.install), before)
        self.assertEqual(self.marker(self.root / "Cone.previous"), "aaaaaaaa")
        self.update("--rollback")
        self.assertEqual(self.marker(self.install), "aaaaaaaa")

    def test_a_redirected_update_says_where_from_before_it_downloads(self):
        self.publish(self.B)
        said = self.update().stdout
        self.assertIn(f"Using {self.site} (CONE_UPDATE_URL)", said)
        self.assertLess(said.index("(CONE_UPDATE_URL)"), said.index("Downloading"))

    def test_nothing_to_roll_back_to(self):
        before = self.contents(self.install)
        self.assertIn("nothing to roll back to", self.update("--rollback", ok=False).stderr)
        self.assertEqual(self.contents(self.install), before)

    def test_a_bad_checksum_is_refused_and_the_install_untouched(self):
        # the archive is a good one: only what latest.json says its SHA-256 is differs
        self.publish(self.B)
        latest = json.loads((self.site / "latest.json").read_text(encoding="utf-8"))
        latest["archives"][self.PLATFORM]["sha256"] = "0" * 64
        (self.site / "latest.json").write_text(json.dumps(latest), encoding="utf-8")
        before = self.contents(self.install)
        run = self.update(ok=False)
        self.assertIn("is not the release's file", run.stderr)
        self.assertNotIn("Unpacking", run.stdout)
        self.assertEqual(self.contents(self.install), before)
        self.assertEqual(self.names(), {"Cone", "Cone.lock"})

    def test_a_damaged_archive_leaves_the_install(self):
        archive = self.publish(self.B)
        archive.write_bytes(b"not an archive")
        latest = json.loads((self.site / "latest.json").read_text(encoding="utf-8"))
        latest["archives"][self.PLATFORM]["sha256"] = hashlib.sha256(b"not an archive").hexdigest()
        (self.site / "latest.json").write_text(json.dumps(latest), encoding="utf-8")
        before = self.contents(self.install)
        self.assertIn("the update failed", self.update(ok=False).stderr)
        self.assertEqual(self.contents(self.install), before)
        self.assertEqual(self.names(), {"Cone", "Cone.lock"})

    def test_killed_while_unpacking_leaves_the_install_working(self):
        self.publish(self.B)
        self.update()
        self.publish(self.C)
        before = self.contents(self.install)
        held = self.root / "held"
        script = self.root / "held_unpack.py"
        script.write_text(HELD_UNPACK, encoding="utf-8")
        process = subprocess.Popen([sys.executable, str(script), str(self.install / "tools" / "congo"),
                                    str(held)], cwd=self.root, env=self.env,
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            deadline = time.monotonic() + 60
            while not held.exists():
                self.assertIsNone(process.poll(), "the update ended before it was killed")
                self.assertLess(time.monotonic(), deadline, "the update never began to unpack")
                time.sleep(0.05)
            # while it holds the install, a second run is turned away
            self.assertIn("another congo update", self.update(ok=False).stderr)
        finally:
            process.kill()
            process.wait()
        held.unlink()
        script.unlink()
        self.assertTrue((self.root / "Cone.update").is_dir(), "killed part way: it left its folder")
        self.assertEqual(self.contents(self.install), before)
        # the install still runs, and the next update clears up and goes through
        self.assertIn("Installed Cone bbbbbbbb", self.update("--check").stdout)
        self.update()
        self.assertEqual(self.marker(self.install), "cccccccc")
        self.assertEqual(self.marker(self.root / "Cone.previous"), "bbbbbbbb")
        self.assertEqual(self.names(), {"Cone", "Cone.previous", "Cone.lock"})

    def test_what_a_killed_run_moved_aside_is_put_back(self):
        self.publish(self.B)
        self.update()
        # as a Windows rollback leaves it, killed between the release kept coming into place
        # and the one it left being renamed to .previous
        (self.root / "Cone.previous").rename(self.root / "Cone.rollback")
        self.update("--rollback")
        self.assertEqual(self.marker(self.install), "aaaaaaaa")
        self.assertEqual(self.names(), {"Cone", "Cone.previous", "Cone.lock"})

    def test_a_file_url_and_not_plain_http(self):
        self.publish(self.B)
        self.env["CONE_UPDATE_URL"] = "http://127.0.0.1:9/"
        self.assertIn("https://", self.update(ok=False).stderr)
        self.env["CONE_UPDATE_URL"] = self.site.as_uri()
        self.update()
        self.assertEqual(self.marker(self.install), "bbbbbbbb")

    def test_a_release_without_this_platform(self):
        self.publish(self.B)
        latest = json.loads((self.site / "latest.json").read_text(encoding="utf-8"))
        del latest["archives"][self.PLATFORM]
        (self.site / "latest.json").write_text(json.dumps(latest), encoding="utf-8")
        before = self.contents(self.install)
        self.assertIn("no download for " + self.PLATFORM, self.update("--check").stdout)
        self.assertIn("no download for " + self.PLATFORM, self.update(ok=False).stderr)
        self.assertEqual(self.contents(self.install), before)

    def test_a_folder_that_is_no_install_is_not_taken_for_the_one_kept(self):
        self.publish(self.B)
        (self.root / "Cone.previous").mkdir()
        (self.root / "Cone.previous" / "mine.txt").write_text("mine")
        before = self.contents(self.install)
        self.assertIn("not a Cone install", self.update(ok=False).stderr)
        self.assertEqual(self.contents(self.install), before)
        self.assertEqual((self.root / "Cone.previous" / "mine.txt").read_text(), "mine")

    @unittest.skipUnless(IS_WINDOWS, "Windows refuses to rename a folder holding an open file")
    def test_an_install_in_use_is_left_as_it_was(self):
        self.publish(self.B)
        self.update()
        self.publish(self.C)
        before = self.contents(self.install)
        with (self.install / "marker.txt").open("rb"):
            self.assertIn("Something may be using it", self.update(ok=False).stderr)
        self.assertEqual(self.contents(self.install), before)
        self.assertEqual(self.marker(self.root / "Cone.previous"), "aaaaaaaa")
        self.assertEqual(self.names(), {"Cone", "Cone.previous", "Cone.lock"})

    def test_a_checkout_is_not_updated(self):
        run = subprocess.run([sys.executable, str(HERE / "congo.py"), "update"], env=self.env,
                             capture_output=True, encoding="utf-8", timeout=60)
        self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
        self.assertIn("is not an installed Cone", run.stderr)


def all_test_ids() -> list[str]:
    """Every test of this module as 'Class.method', in the order unittest runs them."""
    found: list[str] = []

    def walk(suite):
        for item in suite:
            if isinstance(item, unittest.TestSuite):
                walk(item)
            else:
                found.append(item.id().split(".", 1)[1] if item.id().startswith("__main__.")
                             else item.id())
    walk(unittest.defaultTestLoader.loadTestsFromModule(sys.modules["__main__"]))
    return found


def parallel_tasks() -> list[list[str]]:
    """The test ids split into groups, each run by a process of its own: one
    group per test, except the classes that build the Cone Congo (it is built
    into tools/congo/build, so the two are one group, one process, built once)."""
    cone_congo = ("ConeCongoParity.", "ConeCongoMsvcEnvironment.")
    ids = all_test_ids()
    together = [i for i in ids if i.startswith(cone_congo)]
    tasks = [[i] for i in ids if not i.startswith(cone_congo)]
    if together:
        tasks.insert(0, together)    # the long ones first
    return tasks


class WindowsLinkLine(unittest.TestCase):
    """The link line on Windows, read with the host faked so it runs anywhere:
    no link is incremental, debug or release, stripped or not."""

    def test_no_link_is_incremental(self):
        from unittest import mock
        linker = congo.Linker.__new__(congo.Linker)
        linker.tool = "link.exe"
        linker.conestd = Path("conestd.lib")
        for release in (False, True):
            for strip in (False, True):
                with mock.patch.object(congo, "IS_WINDOWS", True):
                    line = linker.command([Path("a.obj")], Path("prog.exe"), [], [],
                                          release=release, strip=strip)
                self.assertIn("/INCREMENTAL:NO", line)


class UnixLinkLine(unittest.TestCase):
    """The link line on Linux and macOS, read with the host faked so it runs
    anywhere: a release link drops the sections nothing reaches (--gc-sections
    for ELF, -dead_strip for Mach-O), as /OPT:REF does on Windows, and a debug
    link keeps them all. Whether the linker keeps what a program needs is the
    Linux gate's to show; this holds only what Congo asks for."""

    def line(self, host: str, release: bool, libraries=(), paths=()) -> list[str]:
        from unittest import mock
        linker = congo.Linker.__new__(congo.Linker)
        linker.tool = "cc"
        linker.conestd = Path("conestd.a")
        with tempfile.TemporaryDirectory() as folder, \
                mock.patch.object(congo, "IS_WINDOWS", False), \
                mock.patch.object(congo, "HOST_OS", host):
            return linker.command([Path("a.o")], Path(folder) / "prog", list(libraries), list(paths), release=release)

    def test_an_elf_release_link_drops_the_sections_nothing_reaches(self):
        line = self.line("linux", True)
        self.assertIn("-Wl,--gc-sections", line)
        self.assertNotIn("-Wl,-dead_strip", line)
        # before the output name, with the rest of the options
        self.assertLess(line.index("-Wl,--gc-sections"), line.index("-o"))

    def test_a_mach_o_release_link_dead_strips(self):
        line = self.line("macos", True)
        self.assertIn("-Wl,-dead_strip", line)
        self.assertNotIn("-Wl,--gc-sections", line)

    def test_a_debug_link_keeps_every_section(self):
        for host in ("linux", "macos"):
            line = self.line(host, False)
            self.assertNotIn("-Wl,--gc-sections", line)
            self.assertNotIn("-Wl,-dead_strip", line)

    def test_the_dynamic_list_that_exports_the_shims_names_stays(self):
        self.assertTrue(any(a.startswith("-Wl,--dynamic-list=") for a in self.line("linux", True)))

    def test_a_mach_o_link_names_no_dynamic_list(self):
        # Apple's linker has no --dynamic-list, and the shim it exports is Linux's alone
        for release in (True, False):
            self.assertFalse(any(a.startswith("-Wl,--dynamic-list") for a in self.line("macos", release)))

    def test_a_mach_o_link_looks_in_homebrews_folder_last(self):
        # after the packages' own paths, only where a package names a library, and on macOS alone
        from unittest import mock
        with tempfile.TemporaryDirectory() as brew, mock.patch.object(congo, "HOMEBREW_LIB", Path(brew)):
            line = self.line("macos", False, ["SDL3"], [Path("own")])
            self.assertLess(line.index("-Lown"), line.index(f"-L{brew}"))
            self.assertNotIn(f"-L{brew}", self.line("macos", False))
            self.assertNotIn(f"-L{brew}", self.line("linux", False, ["SDL3"]))

    def test_a_native_library_is_looked_for_in_homebrews_folder(self):
        # what a Mac without pkg-config finds; the package's own paths come first, and Linux does not look there
        from unittest import mock
        with tempfile.TemporaryDirectory() as brew, tempfile.TemporaryDirectory() as own, \
                mock.patch.object(congo, "HOMEBREW_LIB", Path(brew)):
            there = Path(brew) / "libNoSuchLib.dylib"
            there.write_bytes(b"")
            self.assertEqual(congo.linker_search("NoSuchLib", [Path(own)], "macos"), there)
            self.assertIsNone(congo.linker_search("NoSuchLib", [Path(own)], "linux"))
            nearer = Path(own) / "libNoSuchLib.dylib"
            nearer.write_bytes(b"")
            self.assertEqual(congo.linker_search("NoSuchLib", [Path(own)], "macos"), nearer)

PROBE = """
    mod probe;

    import stdio;

    extern {
      fn @c(system) GetModuleHandleW(name: *u8) usize;
      fn @c(system) GetProcAddress(module: usize, name: cstr) usize;
    }

    fn main() i32 {
      let found = GetProcAddress(GetModuleHandleW(null), "cnmalloc_design");
      if found != 0usize { stdio.print <- "heap: cnmalloc\\n"; } else { stdio.print <- "heap: system\\n"; }
      0i32
    }
    """


@unittest.skipUnless(IS_WINDOWS, "cnmalloc is linked by default on Windows alone (row 1459)")
class CnmallocDefault(unittest.TestCase):
    """Row 1459: a Windows program links cnmalloc's cn.lib unless it opts out ('--no-cnmalloc', [build]
    cnmalloc = false, [build] nocnmalloc = [tests]); the probe asks its own process for the shim's name."""

    setUp = Scenarios.setUp
    tearDown = Scenarios.tearDown
    congo = Scenarios.congo
    program_output = Scenarios.program_output
    registry = Scenarios.registry

    def package(self, build: str = "", tests: dict[str, str] | None = None) -> Path:
        folder = self.root / "probe"
        output = "library" if tests else "executable"
        write(folder / "congo.toml",
              f'[package]\nname = "probe"\nversion = "0.1.0"\noutput = "{output}"\n' + build)
        write(folder / "src" / "probe.cone",
              "mod probe;\npub fn one() i32 { 1i32 }\n" if tests else PROBE)
        for name, text in (tests or {}).items():
            write(folder / "tests" / f"{name}.cone", text.replace("probe", name, 1))
            expected = "heap: system\n" if name.startswith("system") else "heap: cnmalloc\n"
            write(folder / "tests" / f"{name}.out", expected)
        return folder

    def test_the_default_is_cnmalloc(self):
        folder = self.package()
        run = self.congo("run", cwd=folder)
        self.assertEqual(self.program_output(run), "heap: cnmalloc\n")

    def test_no_cnmalloc_and_the_manifest_opt_out(self):
        folder = self.package()
        run = self.congo("run", "--no-cnmalloc", cwd=folder)
        self.assertEqual(self.program_output(run), "heap: system\n")
        folder = self.package("\n[build]\ncnmalloc = false\n")
        run = self.congo("run", "--no-cache", cwd=folder)
        self.assertEqual(self.program_output(run), "heap: system\n")

    def test_a_test_opts_out_by_name(self):
        folder = self.package("\n[build]\nnocnmalloc = [\"systemone\"]\n",
                              {"systemone": PROBE, "plainone": PROBE})
        run = self.congo("test", cwd=folder)
        self.assertIn("2 passed", run.stdout + run.stderr)

    def test_a_bad_build_table_is_refused(self):
        for build, words in (("\n[build]\ncnmallock = false\n", "cnmallock"),
                             ("\n[build]\nnocnmalloc = \"alloc\"\n", "nocnmalloc")):
            folder = self.package(build)
            run = self.congo("run", "--no-cache", cwd=folder, ok=False)
            self.assertNotEqual(run.returncode, 0, build)
            self.assertIn(words, run.stdout + run.stderr)

    def test_a_link_variable_that_already_names_cn_lib_is_not_doubled(self):
        folder = self.package()
        self.congo("build", cwd=folder)       # makes cn.lib, beside conestd
        lib = congo.conestd_path(congo.find_conec()).parent / "cnmalloc" / "cn.lib"
        self.assertTrue(lib.is_file(), lib)
        self.env["_LINK_"] = f'"{lib}"'
        run = self.congo("run", "--no-cache", cwd=folder)
        self.assertEqual(self.program_output(run), "heap: cnmalloc\n")
        self.assertIn("_LINK_ already names cn.lib", run.stderr)

    def test_cn_lib_goes_last_on_the_link_line(self):
        from unittest import mock
        linker = congo.Linker.__new__(congo.Linker)
        linker.tool = "link.exe"
        linker.conestd = Path("conestd.lib")
        with mock.patch.object(congo, "IS_WINDOWS", True):
            line = linker.command([Path("a.obj")], Path("prog.exe"), [], [], extra=["cn.lib"])
        self.assertEqual(line[-1], "cn.lib")
        self.assertGreater(line.index("cn.lib"), line.index("msvcrt.lib"))


class CnLibFreshness(unittest.TestCase):
    """cn.lib's freshness is a stamp of its inputs, not a comparison of file times: a fresh install's
    files are dated by the zip (hours ahead of the clock west of UTC), and a time comparison rebuilt
    cn.lib on every call until the clock caught up (the download smoke test timed out, 22 Dec 2026)."""

    def test_an_install_dated_in_the_future_builds_once_and_is_then_fresh(self):
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            conec, conestd = root / "bin" / "conec.exe", root / "bin" / "conestd.lib"
            src = root / "repo" / "packages" / "cnmalloc"
            for f in (conec, conestd, src / "shim" / "build-cn.ps1", src / "shim" / "cn.c",
                      src / "src" / "cn.cone", src / "congo.toml"):
                write(f, "x")
                future = time.time() + 86400
                os.utime(f, (future, future))
            builds = []

            def fake_run(cmd, **kwargs):          # stands in for build-cn.ps1; a loop stops at 6 builds
                builds.append(cmd)
                if len(builds) > 5:
                    raise AssertionError("cn.lib is being rebuilt again and again")
                out = Path(cmd[cmd.index("-Out") + 1])
                write(out / "cn.lib", "lib")
                return _real_subprocess.CompletedProcess(cmd, 0, b"", b"")

            with mock.patch.object(congo, "REPO", root / "repo"), \
                    mock.patch.dict(os.environ, {"CONESTD": str(conestd)}), \
                    mock.patch.dict(congo._CN_STATE, clear=True), \
                    mock.patch.object(congo.subprocess, "run", fake_run):
                first = congo.cnmalloc_lib(conec)
                self.assertEqual(len(builds), 1)
                congo._CN_STATE.clear()           # a second process: no memory of the first
                self.assertEqual(congo.cnmalloc_lib(conec), first)
                self.assertEqual(len(builds), 1)
                later = time.time() + 2 * 86400   # a newer conestd still rebuilds
                os.utime(conestd, (later, later))
                congo._CN_STATE.clear()
                congo.cnmalloc_lib(conec)
                self.assertEqual(len(builds), 2)
                for count, changed in enumerate((conec, src / "src" / "cn.cone"), 3):   # so does a changed conec or source
                    write(changed, "changed, and longer")
                    congo._CN_STATE.clear()
                    congo.cnmalloc_lib(conec)
                    self.assertEqual(len(builds), count)


@unittest.skipIf(CONGO_EXE, "tools/trustmap.py drives congo.py, not the Cone Congo")
class TrustMap(unittest.TestCase):
    """tools/trustmap.py, over one package: it stands in for congo.compile_unit
    and reads the lines of 'conec --report-trust', and a change to either can
    stop it counting without any other test noticing. The package is the test's
    own, trustprobe: a real package stops having sites as the trust sweep marks
    them, and the test would go red with nothing broken."""

    # One dereference of a raw pointer and one call of an unvouched extern, outside any trust
    SOURCE = """mod trustprobe;

extern fn @c abs(x: i32) i32;

pub fn peek(p: *i32) i32 {
  return *p;
}

pub fn magnitude(x: i32) i32 {
  return abs(x);
}
"""
    TEST = """mod probe;

import trustprobe;

extern fn @c abs(x: i32) i32;

fn main() i32 {
  var v: i32 = 3;
  let p: *i32 = &v as *i32;
  return *p - abs(-3);
}
"""

    def test_one_package_and_its_tests(self):
        sys.path.insert(0, str(HERE.parent))
        import trustmap
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "map"
            pkgs = Path(tmp) / "pkgs" / "trustprobe"
            (pkgs / "src").mkdir(parents=True)
            (pkgs / "tests").mkdir()
            (pkgs / "congo.toml").write_text('[package]\nname = "trustprobe"\nversion = "0.1.0"\noutput = "library"\n',
                                             encoding="utf-8")
            (pkgs / "src" / "trustprobe.cone").write_text(self.SOURCE, encoding="utf-8")
            (pkgs / "tests" / "probe.cone").write_text(self.TEST, encoding="utf-8")
            (pkgs / "tests" / "probe.out").write_text("", encoding="utf-8")
            run = subprocess.run(
                [sys.executable, str(HERE.parent / "trustmap.py"), "--conec", str(congo.find_conec()),
                 "--packages-dir", str(pkgs.parent), "--only", "trustprobe", "--out", str(out)],
                env=dict(os.environ, CONGO_HOME=str(Path(tmp) / "home")),
                capture_output=True, text=True, encoding="utf-8", errors="replace")
            self.assertEqual(run.returncode, 0, run.stderr[-4000:] + run.stdout[-4000:])
            runs = [json.loads(line) for line in (out / "raw.jsonl").read_text(encoding="utf-8").splitlines()]
            self.assertEqual({r["phase"] for r in runs}, {"src", "test"})
            lines = [line for r in runs for line in r["text"].splitlines()]
            # A line trustmap cannot read is a site it silently does not count
            unread = [line for line in lines
                      if not (trustmap.SITE.match(line) or trustmap.GENERIC.match(line)
                              or trustmap.PTROPS.match(line)
                              or line.startswith("unreported-pointer-operations "))]
            self.assertEqual(unread[:5], [])
            # Exactly the probe's own sites, in the package's source and in its test
            sites = [line.split() for line in (out / "sites.txt").read_text(encoding="utf-8").splitlines()]
            for where in ("src/trustprobe.cone", "tests/probe.cone"):
                self.assertEqual(sorted({s[0] for s in sites if where in s[1]}), ["deref", "extern"], sites)
            self.assertEqual({s[0] for s in sites}, {"deref", "extern"}, sites)


class RunIsolation(unittest.TestCase):
    """Row 1489: this run's Congo home is its own, and the real one is left
    as it was found."""

    def test_congo_home_is_this_runs_own_folder_not_the_real_one(self):
        home = congo.congo_home()
        self.assertEqual(home.resolve(), RUN_HOME)
        self.assertNotEqual(home.resolve(), REAL_HOME.resolve())
        self.assertFalse(RUN_HOME.is_relative_to(REAL_HOME.resolve()), RUN_HOME)
        self.assertTrue(RUN_HOME.is_relative_to(Path(tempfile.gettempdir()).resolve()), RUN_HOME)

    def test_a_test_that_sets_the_home_puts_this_runs_back(self):
        # MsvcEnvironmentCache is the one that sets it for the process
        case = MsvcEnvironmentCache("test_a_template_keeps_the_environment_around_it")
        case.setUp()
        try:
            self.assertNotEqual(Path(os.environ["CONGO_HOME"]).resolve(), RUN_HOME)
        finally:
            case.tearDown()
        self.assertEqual(Path(os.environ["CONGO_HOME"]).resolve(), RUN_HOME)

    def test_a_child_without_its_own_home_gets_this_runs(self):
        if not IS_WINDOWS:
            self.skipTest("clean_environment is the Windows consoles'")
        self.assertEqual(Path(clean_environment()["CONGO_HOME"]).resolve(), RUN_HOME)

    def test_the_real_home_is_as_the_run_found_it(self):
        if not STRICT_HOME:
            self.skipTest("~/.congo is every Congo's on this machine; name a fresh"
                          " CONGO_HOME to check that this run leaves it alone")
        self.assertEqual(home_snapshot(REAL_HOME), REAL_HOME_BEFORE,
                         f"something wrote to the real Congo home {REAL_HOME}")


class TestTimeLimit(unittest.TestCase):
    """Exercises the per-test limit itself: a child that sleeps past a 2 s limit
    is killed with the process it started, and the failure names this test and
    the command."""

    def test_a_child_past_the_limit_is_killed_with_its_children_and_named(self):
        with tempfile.TemporaryDirectory() as tmp:
            pidfile = Path(tmp) / "grandchild.pid"
            code = textwrap.dedent("""
                import subprocess, sys, time
                g = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(120)'])
                open(sys.argv[1], 'w').write(str(g.pid))
                time.sleep(120)
            """)
            started = time.monotonic()
            with limit_scope(self.id(), 2):
                with self.assertRaises(TestTimedOut) as caught:
                    subprocess.run([sys.executable, "-c", code, str(pidfile)], capture_output=True)
            self.assertLess(time.monotonic() - started, 30)
            message = str(caught.exception)
            self.assertIn(self.id(), message)
            self.assertIn("2 s limit", message)
            self.assertIn("time.sleep(120)", message)        # the command line
            grandchild = int(pidfile.read_text())
            for _ in range(50):
                if not self.alive(grandchild):
                    break
                time.sleep(0.1)
            self.assertFalse(self.alive(grandchild), "the child's child is still running")

    def test_a_wait_without_a_timeout_is_limited_too(self):
        child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(120)"])
        with limit_scope(self.id(), 1):
            with self.assertRaises(TestTimedOut):
                child.wait()
        self.assertNotEqual(child.wait(timeout=30), 0)     # killed: it ends, though not at once

    def test_a_timeout_the_caller_gave_stays_the_callers(self):
        with limit_scope(self.id(), 60):
            with self.assertRaises(_real_subprocess.TimeoutExpired):
                subprocess.run([sys.executable, "-c", "import time; time.sleep(120)"], timeout=1)

    @staticmethod
    def alive(pid: int) -> bool:
        if IS_WINDOWS:
            out = _real_subprocess.run(["tasklist", "/FI", f"PID eq {pid}", "/NH"],
                                       capture_output=True, text=True).stdout
            return f" {pid} " in out
        try:
            os.kill(pid, 0)
        except OSError:
            return False
        return True


def run_in_parallel(jobs: int) -> int:
    """The suite on `jobs` processes, each a serial run of some of its tests; one
    summary line at the end, as unittest prints it."""
    import concurrent.futures
    started = time.monotonic()
    tasks = parallel_tasks()
    totals = {"ran": 0, "failures": 0, "errors": 0, "skipped": 0, "other": 0}
    failed_output: list[str] = []

    def run(group: list[str]) -> tuple[list[str], str]:
        done = subprocess.run([sys.executable, str(HERE / "test_congo.py"), "-v", *group],
                              stdin=subprocess.DEVNULL, capture_output=True, text=True,
                              encoding="utf-8", errors="replace", timeout=3 * 3600)
        return group, done.stderr + (done.stdout if done.returncode else "")

    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        for group, text in pool.map(run, tasks):
            sys.stdout.write(text if text.endswith("\n") else text + "\n")
            sys.stdout.flush()
            ran = re.search(r"^Ran (\d+) tests?", text, re.M)
            if not ran:
                totals["other"] += 1
                totals["errors"] += 1
                failed_output.append(f"no result from {', '.join(group)}")
                continue
            totals["ran"] += int(ran.group(1))
            last = text.rstrip().splitlines()[-1]
            for key in ("failures", "errors", "skipped"):
                found = re.search(rf"\b{key}=(\d+)", last)
                if found:
                    totals[key] += int(found.group(1))
    elapsed = time.monotonic() - started
    ran = totals["ran"]
    print("-" * 70)
    print(f"Ran {ran} test{'' if ran == 1 else 's'} in {elapsed:.3f}s\n")
    bad = totals["failures"] + totals["errors"]
    details = [f"{k}={totals[k]}" for k in ("failures", "errors", "skipped") if totals[k]]
    if bad:
        print(f"FAILED ({', '.join(details)})")
    else:
        print("OK" + (f" ({', '.join(details)})" if details else ""))
    return 1 if bad else 0


@unittest.skipUnless(IS_WINDOWS, "runtime DLLs are placed on Windows only")
class RuntimeStore(unittest.TestCase):
    """Runtime DLLs are hard links to one stored copy per content (row 1357),
    and every writer deletes a target before writing, so a rebuild in one
    worktree never changes the bytes another worktree's link shows."""

    def setUp(self):
        import unittest.mock
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name).resolve()
        self.addCleanup(self.tmp.cleanup)
        self.store = self.root / "store"
        patch = unittest.mock.patch.dict(os.environ, {"CONGO_DLL_STORE": str(self.store)})
        patch.start()
        self.addCleanup(patch.stop)
        self.src = self.root / "src"
        self.src.mkdir()
        for w in ("wt1", "wt2"):
            (self.root / w).mkdir()

    def sha(self, p: Path) -> str:
        import hashlib
        return hashlib.sha256(p.read_bytes()).hexdigest()

    def test_two_worktrees_share_one_stored_copy_and_a_rebuild_does_not_write_through(self):
        dll = self.src / "x.dll"
        dll.write_bytes(b"MZ-one" * 1000)
        one = self.sha(dll)
        self.assertTrue(congo.copy_runtime(dll, self.root / "wt1", "x"))
        self.assertTrue(congo.copy_runtime(dll, self.root / "wt2", "x"))
        a, b = self.root / "wt1" / "x.dll", self.root / "wt2" / "x.dll"
        stored = self.store / one / "x.dll"
        self.assertTrue(stored.is_file())
        self.assertEqual(os.stat(a).st_ino, os.stat(b).st_ino)
        self.assertEqual(os.stat(a).st_ino, os.stat(stored).st_ino)
        self.assertEqual(os.stat(a).st_nlink, 3)
        # Unchanged: nothing is placed again
        self.assertFalse(congo.copy_runtime(dll, self.root / "wt1", "x"))
        # The DLL changes; worktree 1 rebuilds. Worktree 2's bytes stay.
        dll.write_bytes(b"MZ-two" * 1000)
        two = self.sha(dll)
        self.assertTrue(congo.copy_runtime(dll, self.root / "wt1", "x"))
        self.assertEqual(self.sha(a), two)
        self.assertEqual(self.sha(b), one)
        self.assertEqual(self.sha(stored), one)
        self.assertNotEqual(os.stat(a).st_ino, os.stat(b).st_ino)

    def test_copy_if_changed_unlinks_before_it_writes(self):
        shared = self.root / "wt1" / "k.spv"
        shared.write_bytes(b"old")
        other = self.root / "wt2" / "k.spv"
        os.link(shared, other)
        new = self.src / "k.spv"
        new.write_bytes(b"new!")
        self.assertTrue(congo.copy_if_changed(new, shared))
        self.assertEqual(shared.read_bytes(), b"new!")
        self.assertEqual(other.read_bytes(), b"old")

    def test_without_a_store_it_copies(self):
        os.environ["CONGO_DLL_STORE"] = str(self.root / "nodir" / "deeper" / "store")
        dll = self.src / "y.dll"
        dll.write_bytes(b"abc")
        self.assertTrue(congo.copy_runtime(dll, self.root / "wt1", "y"))
        self.assertEqual((self.root / "wt1" / "y.dll").read_bytes(), b"abc")


if __name__ == "__main__":
    # 'test_congo.py -j N' runs the tests on N processes (-j 1: one process,
    # as ever); with no -j, half the logical processors. Test names given on
    # the command line are run in this process, as unittest runs them
    argv = sys.argv[1:]
    jobs = max(1, (os.cpu_count() or 2) // 2)
    if argv[:1] in (["-j"], ["--jobs"]) and len(argv) >= 2:
        jobs = int(argv[1])
        argv = argv[2:]
    elif argv[:1] == ["-v"] or argv:
        jobs = 1
    if jobs > 1 and not argv:
        sys.exit(run_in_parallel(jobs))
    try:
        unittest.main(argv=[sys.argv[0], *(argv or ["-v"])], verbosity=2)
    except SystemExit as done:
        code = done.code
    # The real Congo home is as the run found it (RunIsolation checks it
    # at its own turn; this is after the last test)
    if STRICT_HOME and home_snapshot(REAL_HOME) != REAL_HOME_BEFORE:
        print(f"FAIL: this run changed the Congo home {REAL_HOME}", file=sys.stderr)
        code = code or 1
    sys.exit(code)
