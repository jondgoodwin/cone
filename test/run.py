#!/usr/bin/env python3
"""Cone compiler test suite.

Runs every scenario under ``test/cases/`` and asserts what its category and its
expectations claim. Python 3.11+, no third-party dependencies.

    python test/run.py                  run everything (R1.7)
    python test/run.py core             run one group
    python test/run.py core_overload    run one scenario
    python test/run.py --since          run what a diff implies (R2.5)
    python test/run.py --list --since   print that selection, run nothing
    python test/run.py --list           print what would run, run nothing (R2.6)
    python test/run.py --coverage       ErrorCode coverage, run nothing (R6.4)
    python test/run.py --build          build the compiler first (R1.1)
    python test/run.py --bless          record what the compiler produced (R4.2)
    python test/run.py --bless-codes    regenerate test/codes.toml (R5.2)
    python test/run.py --allow-no-link  exit 0 on a machine with no linker

The runner's whole vocabulary is the command line, the exit code, stderr,
stdout, and the files a run produced (R2.7). It knows nothing about compiler
internals beyond the diagnostic text format and the ``ErrorCode`` enum it reads
out of ``compiler/c/shared/error.h`` -- and, for ``--since``, the checked-in
claims in ``test/tags.toml`` about which phases a source path can reach.

Every requirement in ``workitems/done/add-test-suite.md`` is implemented, with
one caveat recorded there: the POSIX branches have never run. Any scenario asking
for something that is not implemented is a hard configuration error rather than
something quietly ignored.

``compiler/c/doc/diagnostics/test-suite.md`` is the authoring guide -- which group to touch, what to
assert, and how expectations are written.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import difflib
import os
import platform
import re
import shlex
import subprocess
import sys
import textwrap
import threading
import time
import tomllib
from dataclasses import dataclass, field
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
from _run import BUILD, LONG, SHORT, RunTimeout, kill_tree, run as run_limited  # noqa: E402
# The note checker beside this file, imported by path so that a caller's working
# directory and sys.path never decide which one is read
import importlib.util as _importutil
_nc_spec = _importutil.spec_from_file_location("notecheck", Path(__file__).resolve().with_name("notecheck.py"))
_notecheck = _importutil.module_from_spec(_nc_spec)
_nc_spec.loader.exec_module(_notecheck)
notecheck_main = _notecheck.main
notecheck_selftest = _notecheck.selftest
# The examples in conec --explain's texts, checked the same way (test/explain_check.py)
_ex_spec = _importutil.spec_from_file_location("explain_check", Path(__file__).resolve().with_name("explain_check.py"))
_explain_check = _importutil.module_from_spec(_ex_spec)
_ex_spec.loader.exec_module(_explain_check)
explain_main = _explain_check.main
CASES = REPO / "test" / "cases"
CODES_TOML = REPO / "test" / "codes.toml"
TAGS_TOML = REPO / "test" / "tags.toml"
ERROR_H = REPO / "compiler" / "c" / "shared" / "error.h"
# The C sources the build compiles: the compiler, and the conestd runtime.
C_SOURCE_DIRS = (Path("compiler") / "c", Path("packages") / "conestd")
# The conestd library's own sources, Cone and C. Its compile also takes in core
# and libc, which the build tracks; the check here does not, so that changing
# core does not stop the suite until the library is rebuilt.
CONESTD_SOURCE_DIRS = (Path("packages") / "conestd",)
IS_WINDOWS = os.name == "nt"
# The host's name in a platform's own expectation file: ``name.linux.out`` is
# what a ``run`` scenario prints on Linux where the C library's spelling of a
# value differs from the one ``name.out`` pins (see ``expectation_file``)
HOST_OS = "windows" if IS_WINDOWS else ("macos" if sys.platform == "darwin" else "linux")
# The host's CPU family: "x86_64" or "arm64" (another machine reports its own
# lowercase name). A scenario's or run's 'cpus' key names the families it is for.
_MACHINE = platform.machine().lower()
HOST_CPU = ("x86_64" if _MACHINE in ("amd64", "x86_64", "x64")
            else "arm64" if _MACHINE in ("arm64", "aarch64") else _MACHINE)
CPU_NAMES = ("x86_64", "arm64")
# The status a program ends with through the C library's 'abort', as a panic
# does: the Microsoft C library's fail-fast, 0xC0000409, or death by SIGABRT
ABORT_STATUS = 0xC0000409 if IS_WINDOWS else -6
# Whether a compile's object format has COMDATs. Mach-O has none: conec leaves
# them out for an Apple target (genlComdatSupport), so a symbol there is
# discardable by being its own atom (.subsections_via_symbols) and not by
# leading a COMDAT. It is the target's format that decides, not the host's:
# an explicit '--triple' names it, and with none it is the host's. See
# ``host_needle``.
def target_has_comdats(options: tuple[str, ...] | None) -> bool:
    for option in options or ():
        if option.startswith("--triple="):
            triple = option[len("--triple="):].lower()
            return not any(name in triple for name in ("apple", "darwin", "macos"))
    return HOST_OS != "macos"
# What Windows ends a program with when a DLL it needs is not found
STATUS_DLL_NOT_FOUND = 0xC0000135


def hard_errors_to_status() -> None:
    """Windows only, once at start-up: the loader's missing-DLL dialog, and
    the other hard-error and file-open boxes, become an exit status.

    A program started without a DLL it needs would otherwise stop at a modal
    dialog on the desktop, waiting for a person (and the test timing out). A
    child process inherits this process's error mode, so every program the
    runner starts, a test program or the compiler, ends with the status
    instead (see 'dll_note'). Running as the debuggee does not prevent the
    dialog; the error mode does. OR-ed into the mode already set, as
    SetErrorMode's documentation advises; no launch passes
    CREATE_DEFAULT_ERROR_MODE, which would undo this."""
    if not IS_WINDOWS:
        return
    import ctypes
    k = ctypes.WinDLL("kernel32")
    k.SetErrorMode.argtypes = [ctypes.c_uint]
    k.SetErrorMode.restype = ctypes.c_uint
    SEM_FAILCRITICALERRORS, SEM_NOOPENFILEERRORBOX = 0x1, 0x8000
    k.SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX | k.SetErrorMode(0))


def dll_note(code: int | None, exe: Path | str) -> str:
    """A line saying that the program, by its full path, did not start
    because a DLL it needs was not found, if it ended with
    STATUS_DLL_NOT_FOUND; empty for any other status. With the loader's dialog
    gone, this line is how a person learns of it."""
    if IS_WINDOWS and code is not None and code & 0xFFFFFFFF == STATUS_DLL_NOT_FOUND:
        return (f"\n{os.path.abspath(exe)} could not start: a DLL it needs was not found"
                " (0xC0000135)")
    return ""

# Tier per group, from the group table in compiler/c/doc/diagnostics/test-suite.md section 1.
# Results are reported tier 0 first, because tier 1 and 2 groups assume the
# foundation works and a foundation break would otherwise be buried under the
# downstream failures it caused (R2.8).
#
# 'driver' is the one group that is not in that table and never will be: it
# tests the compiler's command line rather than the language, so it follows no
# reference-manual chapter (R6.1). It is tier 0 because nothing else means
# anything if conec cannot be invoked.
TIERS = {
    "driver": 0,
    "lexical": 0,
    "core": 0,
    "struct": 1,
    "enum": 1,
    "array": 1,
    "vector": 1,
    "closure": 1,
    "ref": 1,
    "move": 1,
    "region": 2,
    "lifetime": 2,
    "trait": 2,
    "collection": 2,
    "each": 2,
    "corout": 2,
    "stream": 2,
    "typemgmt": 2,
    "generic": 2,
    "module": 2,
    "exception": 2,
    "concurrency": 2,
    "safety": 2,
    "intrinsic": 2,
    "meta": 2,
}

# compiler/c/shared/error.h. Matched exactly, never as "nonzero" (R1.2).
EXIT_NAMES = {
    0: "ExitSuccess",
    1: "ExitError",
    2: "ExitNF",
    3: "ExitMem",
    4: "ExitOpts",
    5: "ExitIndent",
    6: "ExitGen",
}

CATEGORIES = ("compile", "run", "warn", "reject", "recover", "driver")

# The pipeline-phase tags a scenario may carry (R2.4). The group directory
# supplies the feature tag, so 'tags' in cases.toml holds only these. They are
# also the vocabulary test/tags.toml maps a changed source path onto (R2.5),
# which is why the list is pinned here rather than inferred from the corpus: a
# phase no scenario happens to carry today is still a phase.
PHASES = ("parse", "nameres", "typecheck", "flow", "genllvm", "runtime")

# The category's exit status where cases.toml does not override it (R2.10).
# 'driver' has no default: naming the status is the whole point of the category,
# so it is required rather than inherited.
DEFAULT_EXIT = {"compile": 0, "run": 0, "warn": 0, "reject": 1, "recover": 1}

# Categories whose diagnostics are located, and so may carry //~ annotations.
# 'warn' shares the mechanism with 'reject' because a warning is the same enum
# printed in the same format; only the code's block differs.
ANNOTATABLE = ("reject", "warn")

SCENARIO_KEYS = {
    "category", "description", "tags", "diagnostics", "exit", "xfail",
    "run", "unlocated", "check", "argv", "link", "include", "program_exit",
    "stderr_mask", "timeout", "compile_timeout", "link_options", "notes", "no_notes",
    "release_only", "on_demand_only", "cpus", "linux_link",
}

def congo_linker(conestd):
    """Congo's own Linker (tools/congo/congo.py), imported by path: the link line a user's build has."""
    spec = _importutil.spec_from_file_location("congo_for_run", REPO / "tools" / "congo" / "congo.py")
    mod = _importutil.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod.Linker(Path(conestd))


# Row 1324: 'linux_link' names a link behaviour the Linux build leans on, which
# the scenario pins by how its own link ends (run on Linux only)
LINUX_LINKS = ("duplicate", "gc")

# Wall-clock seconds per process (R1.3) where neither the command line nor the
# scenario says otherwise.
DEFAULT_TIMEOUT = 20.0


class SuiteError(Exception):
    """A fault in the suite's own configuration, not in the compiler."""


def parse_timeout(where: str, table: dict, key: str = "timeout") -> float | None:
    """A scenario's own 'timeout' key (or, with key=, 'compile_timeout', read
    the same way): seconds, a positive finite number.

    Every category runs at least one process (conec), so the key applies to
    all six and no category refuses it. TOML would also accept a boolean, a
    string, 0, a negative, 'inf' and 'nan'; each is refused here, because a
    key that quietly meant "no limit" or "never" would turn the hang guard the
    timeout exists to be into a hang.
    """
    if key not in table:
        return None
    value = table[key]
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        kind = {bool: "a boolean", str: "a string", list: "a list", dict: "a table"}.get(
            type(value), type(value).__name__)
        raise SuiteError(f"{where}: '{key}' is a number of seconds, not {kind}")
    if value != value or value in (float("inf"), float("-inf")):
        raise SuiteError(f"{where}: '{key}' is a finite number of seconds, not {value}")
    if value <= 0:
        raise SuiteError(f"{where}: '{key}' is a positive number of seconds, not {value:g}")
    return float(value)


def compile_limit(scenario_key: float | None, run_key: float | None, plain: float,
                  command_line: float | None) -> float:
    """The wall-clock limit for each compiler process (conec) of one run.

    'timeout' bounds every process a scenario starts: the compiles, the link and
    the program. A scenario's 'compile_timeout' (or its run entry's own, which
    wins) gives the compiler that many seconds and leaves the program on
    'plain', the limit the other processes get, so a slow compile needs no
    longer wait for a hung program. The key only ever lengthens the compiler's
    limit: the compiler gets the largest of the key, 'plain' and the command
    line, so a 'compile_timeout' below a scenario's 'timeout' never gives the
    compiler less than it had. An explicit --compile-timeout acts as --timeout
    does: the larger of it and the key wins. Without one, a --timeout lengthens
    the key the same way. With no key, the compiler gets 'plain' (raised the
    same way).
    """
    key = run_key if run_key is not None else scenario_key
    limit = plain if key is None else max(key, plain)
    return limit if command_line is None else max(limit, command_line)


def effective_timeout(scenario_timeout: float | None, command_line: float | None) -> float:
    """The wall-clock limit for each process one scenario starts (R1.3).

    A scenario's 'timeout' replaces the default; an explicit --timeout replaces
    the default too, and when a scenario also has a key the larger of the two
    wins, so a slow machine can lengthen a scenario's limit from the command
    line but a short --timeout can never cut a scenario below what it asks for.
    """
    if scenario_timeout is None:
        return DEFAULT_TIMEOUT if command_line is None else command_line
    if command_line is None:
        return scenario_timeout
    return max(scenario_timeout, command_line)


# ---------------------------------------------------------------------------
# Diagnostic identity
# ---------------------------------------------------------------------------

def parse_error_codes(path: Path) -> dict[str, int]:
    """Read ``enum ErrorCode`` so cases can name diagnostics symbolically (R5.1).

    Every member carries an explicit value today, but this still walks the enum
    the way the C compiler does — a member written without one takes the
    previous value plus one — so a code added against the header's own
    convention is read correctly and then reported by ``check_codes_table``
    rather than silently mis-numbered here.
    """
    text = path.read_text(encoding="utf-8", errors="replace")
    match = re.search(r"enum\s+ErrorCode\s*\{(.*?)\}\s*;", text, re.S)
    if not match:
        raise SuiteError(f"no 'enum ErrorCode' found in {path}")
    body = re.sub(r"/\*.*?\*/", "", match.group(1), flags=re.S)
    body = re.sub(r"//[^\n]*", "", body)

    codes: dict[str, int] = {}
    value = 0
    for item in body.split(","):
        item = item.strip()
        if not item:
            continue
        member = re.fullmatch(r"([A-Za-z_]\w*)\s*(?:=\s*(\d+))?", item)
        if not member:
            raise SuiteError(f"cannot read enum member {item!r} in {path}")
        if member.group(2) is not None:
            value = int(member.group(2))
        codes[member.group(1)] = value
        value += 1

    # Two names for one number is the failure this walk cannot otherwise see.
    # Scenarios name a code symbolically and the runner matches on the number, so
    # a shared number makes two conditions indistinguishable: an expectation
    # naming one is satisfied by the other, and a report can only guess which
    # name to print. The table check below compares names to numbers and so
    # passes a collision through; this is the check that does not.
    collisions = {}
    for name, number in codes.items():
        collisions.setdefault(number, []).append(name)
    shared = {n: names for n, names in collisions.items() if len(names) > 1}
    if shared:
        lines = [f"{path.relative_to(REPO).as_posix()}: one number, more than one name (R5.1)."]
        for number in sorted(shared):
            lines.append(f"    {number} = {', '.join(shared[number])}")
        lines.append("  give the later-added code the next free number; never renumber the older one")
        raise SuiteError("\n".join(lines))
    return codes


CODES_HEADER = """\
# ErrorCode name to number, pinned (R5.2).
#
# Regenerate with:  python test/run.py --bless-codes
# and review the diff. The runner compares this table against
# compiler/c/shared/error.h before any case runs, and fails naming exactly
# which codes moved.
#
# These numbers are a published interface. Scenarios name codes symbolically
# (R5.1) but the compiler prints the number, so a renumber would invalidate
# every expectation at once and none of them loudly. Explicit values in error.h
# remove that hazard at the source; this table is defense in depth, catching a
# code added without following the header's convention.
#
# Written in the header's own declaration order, so the diff of a code added at
# the end of its block is one line.

"""


def write_codes_table(path: Path, codes: dict[str, int]) -> None:
    """R5.2. Generated, checked in, and verified against the source."""
    lines = [CODES_HEADER]
    for name, value in codes.items():
        lines.append(f"{name} = {value}\n")
    path.write_text("".join(lines), encoding="utf-8", newline="\n")


def check_codes_table(codes: dict[str, int], path: Path) -> None:
    """R5.2. Assert the checked-in table still describes ``error.h``.

    This runs before any case does, and a mismatch is a fault in the suite's own
    configuration rather than a compiler failure: every expectation in the corpus
    is matched on the number the compiler printed, so a renumber makes the whole
    corpus wrong at once. Failing here says so once, by name, instead of leaving
    it to be inferred from a page of unrelated-looking case failures.
    """
    if not path.exists():
        raise SuiteError(
            f"no pinned ErrorCode table at {path.relative_to(REPO).as_posix()} (R5.2)\n"
            f"  generate it with: python test/run.py --bless-codes"
        )
    try:
        with path.open("rb") as handle:
            table = tomllib.load(handle)
    except tomllib.TOMLDecodeError as broken:
        raise SuiteError(f"{path}: {broken}") from None

    bad = sorted(name for name, value in table.items() if not isinstance(value, int))
    if bad:
        raise SuiteError(f"{path}: not a number: {', '.join(bad)}")

    added = [n for n in codes if n not in table]
    removed = [n for n in table if n not in codes]
    moved = [(n, table[n], codes[n]) for n in codes if n in table and table[n] != codes[n]]
    if not (added or removed or moved):
        return

    lines = [
        f"{path.relative_to(REPO).as_posix()} no longer matches "
        f"{ERROR_H.relative_to(REPO).as_posix()} (R5.2)."
    ]
    if moved:
        lines.append("  renumbered, which invalidates every expectation naming them:")
        lines += [f"    {n}: {was} -> {now}" for n, was, now in moved]
    if added:
        lines.append("  in error.h, not in the table:")
        lines += [f"    {n} = {codes[n]}" for n in added]
    if removed:
        lines.append("  in the table, not in error.h:")
        lines += [f"    {n} = {table[n]}" for n in removed]
    lines.append("  regenerate with: python test/run.py --bless-codes, then review the diff")
    raise SuiteError("\n".join(lines))


@dataclass(frozen=True)
class Diagnostic:
    """One counted diagnostic the compiler actually emitted."""
    code: int
    message: str
    path: str | None
    line: int | None
    col: int | None

    @property
    def is_warning(self) -> bool:
        return self.code >= 3000

    def describe(self, codes_by_number: dict[int, str]) -> str:
        name = codes_by_number.get(self.code, "?")
        where = "no location"
        if self.line is not None:
            where = f"{self.path}:{self.line}:{self.col}"
        return f"{name} ({self.code}) at {where}: {self.message}"


DIAG_RE = re.compile(r"^(Error|Warning) (\d+): (.*)$")
LOC_RE = re.compile(r"\^--- (.*):(\d+):(\d+)$")


def parse_diagnostics(stderr: str) -> list[Diagnostic]:
    """Pull counted diagnostics out of stderr.

    ``errorOutCode`` prints three lines: the ``Error n:``/``Warning n:`` header,
    a ``-->`` echo of the source line, and a caret line carrying the location.
    The location is read from that third line only. The echoed source line
    contains the ``//~`` annotation text, so re-scanning it would match a
    scenario's own expectations back to itself.

    ``errorMsg`` prints the header alone, with no location. ``Uncounted`` (9000)
    prints with neither prefix, as does ``errorExit``'s closing summary, so
    neither is picked up here and neither is counted (R3.6).

    Blank lines between the echo and the caret are skipped, and only blank ones:
    with core.autocrlf on, a CRLF working tree gives the echo loop a trailing
    carriage return that stderr's text mode then turns into a second line
    ending, so the same compile prints differently depending on how git checked
    the scenario out (R4.1).
    """
    lines = stderr.split("\n")
    out: list[Diagnostic] = []
    i = 0
    while i < len(lines):
        header = DIAG_RE.match(lines[i])
        if not header:
            i += 1
            continue
        code, message = int(header.group(2)), header.group(3)
        path = line = col = None
        if i + 1 < len(lines) and lines[i + 1].startswith(" --> "):
            after = i + 2
            while after < len(lines) and not lines[after].strip():
                after += 1
            located = LOC_RE.search(lines[after]) if after < len(lines) else None
            if located:
                path = located.group(1)
                line = int(located.group(2))
                col = int(located.group(3))
                i = after
        out.append(Diagnostic(code, message, path, line, col))
        i += 1
    return out


# ---------------------------------------------------------------------------
# Inline //~ annotations
# ---------------------------------------------------------------------------

ANNOT_RE = re.compile(r"//~(\^*)[ \t]*(.*?)[ \t]*$")
ANNOT_BODY_RE = re.compile(
    r"""^(?P<code>[A-Za-z_]\w*)
         (?::(?P<col>\d+))?
         (?:[ \t]+"(?P<message>(?:[^"\\]|\\.)*)")?
         (?P<flags>(?:[ \t]+[A-Za-z][\w-]*)*)
         $""",
    re.X,
)


FORBID_RE = re.compile(r'^//~!(\^*)[ \t]*"((?:[^"\\]|\\.)*)"[ \t]*$')


@dataclass(frozen=True)
class Forbidden:
    """Text no diagnostic reported on ``line`` of ``path`` may contain: ``//~! "text"``.

    The negative of an annotation's quoted substring. It names no code and no
    column, and it claims nothing: it only fails the scenario when a diagnostic
    on that line carries the text, whatever that diagnostic's code.
    """
    text: str
    line: int
    annot_line: int
    path: str

    def describe(self) -> str:
        return f'"{self.text}" at line {self.line}'


@dataclass(frozen=True)
class Annotation:
    """One expected located diagnostic, written as ``//~`` in the source.

    ``path`` is the file the annotation was written in, which is the scenario's
    own source for most of them and a support module for the rest (R2.12). A
    diagnostic only matches an annotation written in the file the compiler
    reported it against, so the two travel together.
    """
    code_name: str
    code: int
    line: int          # source line the diagnostic must be reported on
    col: int | None
    message: str | None
    follow_on: bool
    annot_line: int    # line the //~ itself sits on, for error reporting
    path: str = ""     # repo-relative posix path of the file it was written in
    last_line: int = 0  # lines in that file, so an EOF diagnostic can match

    def describe(self) -> str:
        where = f"{self.line}:{self.col}" if self.col is not None else f"{self.line}"
        text = f"{self.code_name} ({self.code}) at {where}"
        if self.message is not None:
            text += f' "{self.message}"'
        if self.follow_on:
            text += " follow-on"
        return text

    def describe_in(self, source_rel: str) -> str:
        """The same, naming the file when it is not the scenario's own source."""
        if not self.path or self.path == source_rel:
            return self.describe()
        return f"{Path(self.path).name}: {self.describe()}"


def parse_annotations(source: Path, codes: dict[str, int]) -> list[Annotation]:
    """Read ``//~ Code[:col] ["substring"] [follow-on]`` out of a scenario (R2.9).

    Carets count lines, and an annotation-only line is a line, so successive
    annotations for one code line each take one more caret. ``core_parse_decls``
    depends on this: three diagnostics on one line, reached with ``//~``,
    ``//~^`` and ``//~^^``.
    """
    text = source.read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")
    found: list[Annotation] = []
    for number, line in enumerate(text.split("\n"), start=1):
        at = line.find("//~")
        if at < 0 or line.startswith("//~!", at):
            continue
        marker = ANNOT_RE.match(line[at:])
        carets, body = marker.group(1), marker.group(2)
        parsed = ANNOT_BODY_RE.match(body)
        if not parsed:
            raise SuiteError(
                f"{source}:{number}: cannot read annotation //~{carets} {body!r}\n"
                f'  expected: //~ Code[:col] ["substring"] [follow-on]'
            )
        name = parsed.group("code")
        if name not in codes:
            raise SuiteError(
                f"{source}:{number}: {name!r} is not an ErrorCode in {ERROR_H.name}"
            )
        flags = parsed.group("flags").split()
        unknown = [f for f in flags if f != "follow-on"]
        if unknown:
            raise SuiteError(
                f"{source}:{number}: unknown annotation flag(s) {' '.join(unknown)}"
            )
        target = number - len(carets)
        if target < 1:
            raise SuiteError(f"{source}:{number}: {len(carets)} carets point above line 1")
        message = parsed.group("message")
        if message is not None:
            message = message.replace('\\"', '"').replace("\\\\", "\\")
        found.append(Annotation(
            code_name=name,
            code=codes[name],
            line=target,
            col=int(parsed.group("col")) if parsed.group("col") else None,
            message=message,
            follow_on="follow-on" in flags,
            annot_line=number,
            path=source.relative_to(REPO).as_posix(),
            last_line=count_lines(text),
        ))
    return found


def parse_forbidden(source: Path) -> list[Forbidden]:
    """Read ``//~! "text"`` (and ``//~!^ "text"``, carets counting lines as ``//~`` does)."""
    text = source.read_text(encoding="utf-8", errors="replace")
    if "//~!" not in text:
        return []
    return forbidden_in_text(text, source.relative_to(REPO).as_posix(), str(source))


def forbidden_in_text(text: str, path: str, label: str) -> list[Forbidden]:
    source = label
    text = text.replace("\r\n", "\n")
    found: list[Forbidden] = []
    for number, line in enumerate(text.split("\n"), start=1):
        at = line.find("//~!")
        if at < 0:
            continue
        parsed = FORBID_RE.match(line[at:].rstrip())
        if not parsed:
            raise SuiteError(
                f"{source}:{number}: cannot read annotation {line[at:].strip()!r}\n"
                f'  expected: //~!<carets> "text"')
        carets = parsed.group(1)
        if number - len(carets) < 1:
            raise SuiteError(f"{source}:{number}: {len(carets)} carets point above line 1")
        found.append(Forbidden(
            text=parsed.group(2).replace('\\"', '"').replace("\\\\", "\\"),
            line=number - len(carets), annot_line=number, path=path))
    return found


def forbidden_hits(forbidden: list[Forbidden], actual: list["Diagnostic"]
                   ) -> list[tuple[Forbidden, "Diagnostic"]]:
    """Every (forbidden text, diagnostic) pair where the diagnostic is on the
    text's line, in the file it was written in, and contains it."""
    return [(f, d) for f in forbidden for d in actual
            if d.line == f.line and normalize_path(d.path or "") == f.path
            and f.text in d.message]


MODULE_RE = re.compile(r"^\s*import\s+([A-Za-z_][A-Za-z0-9_]*)", re.M)


def named_source(group_dir: Path, name: str) -> Path | None:
    """The source the suite refers to by ``name``, flat or as a folder.

    A ``.cone`` source is either ``<name>.cone`` or the designated file of a
    folder named for it, ``<name>/<name>.cone``. That is the compiler's own
    lookup, so a folder scenario and a folder support module are reached exactly
    as the language reaches a module folder, and the same name means the same
    thing to the runner and to conec.

    Both spellings at once is a configuration error rather than a preference:
    the compiler takes the flat file and never looks in the folder, so the
    folder's files would sit unread while looking like coverage.
    """
    flat = group_dir / f"{name}.cone"
    designated = group_dir / name / f"{name}.cone"
    # A folder may instead hold a build description named for it, which lists
    # the package's files itself: the compiler is handed that, and sweeps
    # nothing. The folder's .cone files are still what the annotations live in
    described = group_dir / name / f"{name}.conebuild"
    if flat.exists() and designated.exists():
        raise SuiteError(
            f"{group_dir}: {name!r} is written both as {flat.name} and as"
            f" {name}/{designated.name}. The compiler takes the first and never"
            f" reads the folder, so one of them has to go")
    if described.exists() and (flat.exists() or designated.exists()):
        raise SuiteError(
            f"{group_dir}: {name!r} has a build description, {name}/{described.name},"
            f" and a source the compiler could be pointed at instead. One of them"
            f" has to go")
    if flat.exists():
        return flat
    if designated.exists():
        return designated
    if described.exists():
        return described
    folder = group_dir / name
    if folder.is_dir():
        raise SuiteError(
            f"{folder}: a folder holds a module when it holds the file named for"
            f" it, so this one needs {name}.cone as its designated file, or"
            f" {name}.conebuild as its build description")
    return None


def folder_files(source: Path) -> list[Path]:
    """Every ``.cone`` file of a folder source, its designated file first.

    The compiler sweeps the folder, so these files *are* the scenario: they are
    not registered one by one, because listing them would restate what the sweep
    is for. They are what the runner reads annotations out of, since a diagnostic
    reported in a swept file carries that file's path. A build description comes
    first in the same way, followed by every ``.cone`` file beside and beneath it:
    the files it lists and the ones its import lines name, each of which reports
    against itself, and the description reports against itself too.
    """
    if source.parent.name != source.stem:
        return [source]
    return [source] + sorted(p for p in source.parent.rglob("*.cone") if p != source)


def support_closure(sources: list[Path], group_dir: Path, support: set[str]) -> list[Path]:
    """The support modules a scenario pulls in, directly or through another.

    R2.12 registers a support module per group; this says which scenarios each
    one belongs to, which is what lets an annotation live in a support module.
    A diagnostic reported inside an imported file has that file's
    path, and an annotation only matches a diagnostic reported against its own
    file, so without this a diagnostic in a support module could be produced
    but never expected -- which is the hole that left ErrorNoEof uncoverable.

    A support module that is a folder contributes every file of it, for the same
    reason: the compiler sweeps them into the module the scenario imported, and
    each of them reports against itself.
    """
    seen: set[str] = set()
    found: list[Path] = []
    queue = list(sources)
    while queue:
        text = queue.pop().read_text(encoding="utf-8", errors="replace")
        for name in MODULE_RE.findall(normalize(text)):
            if name not in support or name in seen:
                continue
            seen.add(name)
            module = named_source(group_dir, name)
            if module:
                members = folder_files(module)
                found.extend(members)
                queue.extend(members)
    return found


def match_diagnostics(
    expected: list[Annotation], actual: list[Diagnostic],
) -> tuple[list[Annotation], list[Diagnostic]]:
    """Pair annotations with diagnostics; return what was left over on each side.

    A pair needs the same code and the same ``line:column`` (R3.4). Where an
    annotation carries a quoted substring, it is required rather than
    decorative: ``lexical_reject_tokens`` has two diagnostics sharing a code, a
    line and a column, and the substring is the only thing that separates them.
    Annotations carrying one are therefore matched first, so they claim their
    own diagnostic before a substring-less annotation can absorb it.

    One relaxation, for the end of the file. A diagnostic reported at the EOF
    token lands on the last line when the file has no trailing newline, and on
    the line after it when it does — so which line it is depends on a byte no
    editor shows you. An annotation on the final line matches either.
    ``core_parse_unclosed`` is the case: `ErrorNoRCurly` is only ever reported at
    EOF, and without this the scenario would silently break the first time
    anything appended a newline to it.

    An annotation carries the path and length of the file it was written in, so
    a scenario whose annotations span its own source and a support module keys
    each one against the right file rather than against the scenario's.
    """
    unmatched_actual = list(actual)
    unmatched_expected: list[Annotation] = []

    def claim(annotation: Annotation) -> bool:
        for candidate in unmatched_actual:
            if candidate.code != annotation.code:
                continue
            at_eof = (annotation.last_line
                      and annotation.line == annotation.last_line
                      and candidate.line == annotation.last_line + 1)
            if candidate.line != annotation.line and not at_eof:
                continue
            if annotation.col is not None and candidate.col != annotation.col:
                continue
            if normalize_path(candidate.path or "") != annotation.path:
                continue
            if annotation.message is not None and annotation.message not in candidate.message:
                continue
            unmatched_actual.remove(candidate)
            return True
        return False

    for phase in (True, False):
        for annotation in expected:
            if (annotation.message is not None) != phase:
                continue
            if not claim(annotation):
                unmatched_expected.append(annotation)
    return unmatched_expected, unmatched_actual


# ---------------------------------------------------------------------------
# Discovery
# ---------------------------------------------------------------------------

@dataclass(frozen=True)
class Check:
    """A named assertion against a generated artifact (R2.3)."""
    name: str
    target: str
    contains: tuple[str, ...]
    excludes: tuple[str, ...]
    # The stem of a 'link' entry whose object the check reads, in place of the
    # scenario's own: what a package compiled on its own generated
    object: str | None = None
    # A line's text: the check reads only the lines holding it, and for an IR
    # 'define' line, that function's body too. A direct compile builds core into
    # the program, so a check on the test's own symbols names them here rather
    # than reading every line of the module.
    within: str | None = None
    # (regex, count) pairs: exactly 'count' lines of the text (after 'within')
    # must match the regex, by re.search. A count pins an instruction by shape,
    # with no value names in it: six release stores, whatever they are called.
    matches: tuple[tuple[str, int], ...] = ()
    # A 'file' check: the name of a file the compile wrote into the output folder
    file: str | None = None
    # The hosts (HOST_OS names) this check runs on; empty means all. For what
    # one platform's compiler output holds and the others' cannot: the Mac's
    # assembly marks its atoms, a Windows object's COMDATs are not Mach-O's.
    hosts: tuple[str, ...] = ()


def _release_only(where: str, table: dict) -> bool:
    value = table.get("release_only", False)
    if not isinstance(value, bool):
        raise SuiteError(f"{where}: 'release_only' must be true or false")
    return value


def _cpus(where: str, table: dict) -> tuple[str, ...]:
    value = table.get("cpus", [])
    if not isinstance(value, list) or any(c not in CPU_NAMES for c in value):
        raise SuiteError(f"{where}: 'cpus' is a list naming 'x86_64' or 'arm64'")
    return tuple(value)


@dataclass(frozen=True)
class RunSpec:
    name: str
    options: tuple[str, ...]
    compile_timeout: float | None = None
    # Skipped under --debug: this run's expectation is a release build's by design
    release_only: bool = False
    # The CPU families (HOST_CPU names) this run is for; empty means all
    cpus: tuple[str, ...] = ()


@dataclass
class Scenario:
    group: str
    tier: int
    name: str
    category: str
    description: str
    tags: tuple[str, ...]
    source: Path | None          # None for 'driver', which has no Cone source
    diagnostics: int | None
    exit_code: int
    runs: tuple[RunSpec, ...]
    checks: tuple[Check, ...]
    unlocated: tuple[dict, ...]
    # Lines in the source, so an annotation on the final line can also match a
    # diagnostic reported at the EOF token on the line after it.
    last_line: int = 0
    # Every file this scenario's annotations may live in: its own source, then
    # the support modules it imports. Bless writes back to each.
    annot_sources: tuple[Path, ...] = ()
    argv: tuple[str, ...] = ()   # 'driver' only: the whole invocation
    # 'run' only: sources compiled on their own before the scenario's, each to
    # an object of its own, and linked into the program with it
    link: tuple[Path, ...] = ()
    # 'run' only: the compiler options the 'link' sources are built with, where
    # they are not the run's own: a package built with one set of facts and a
    # program importing it with another
    link_options: tuple[str, ...] | None = None
    # 'run' only, Linux only (skipped elsewhere): "duplicate" passes when the
    # link fails with "multiple definition"; "gc" passes when a release link
    # (--gc-sections) drops printFloat (a conestd function the program never calls) and a debug link keeps it
    linux_link: str | None = None
    # 'run' only: the include file each package 'link' builds must generate,
    # byte for byte, pinned beside the program, which compiles against it.
    # Named for its package, so 'include/q.cone' is what 'q/q.conebuild' writes
    includes: tuple[Path, ...] = ()
    # 'run' only: the exit status the program itself must return
    program_exit: int = 0
    # Skipped under --debug: every run's expectation is a release build's by design
    release_only: bool = False
    # The CPU families (HOST_CPU names) the scenario is for; empty means all
    cpus: tuple[str, ...] = ()
    # Skipped under --allmethods: what it expects is that a method nothing refers
    # to is not made
    on_demand_only: bool = False
    # 'run' only: patterns whose matches in the program's stderr are written
    # '<masked>' before it is compared with the .err file: what differs from
    # run to run, such as a thread's identity
    stderr_mask: tuple[str, ...] = ()
    # 'reject' only: text the compiler's output must contain, for the lines under a diagnostic that
    # are no diagnostic of their own
    notes: tuple[str, ...] = ()
    # 'reject' only: text the compiler's output must not contain
    no_notes: tuple[str, ...] = ()
    # Seconds each process of this scenario may run, where the default does not
    # suit it (a program that is slow under load); see effective_timeout
    timeout: float | None = None
    # Seconds each compiler process of this scenario may run, where that
    # differs from 'timeout' (a compile that is slow under load); a run entry
    # may carry its own; see compile_limit
    compile_timeout: float | None = None
    xfail: bool = False
    annotations: list[Annotation] = field(default_factory=list)
    forbidden: list[Forbidden] = field(default_factory=list)

    @property
    def source_rel(self) -> str:
        return self.source.relative_to(REPO).as_posix() if self.source else ""

    @property
    def sort_key(self):
        return (self.tier, self.group, self.name)


def _require_keys(where: str, table: dict, allowed: set[str]) -> None:
    unknown = sorted(set(table) - allowed)
    if unknown:
        raise SuiteError(f"{where}: unknown key(s) {', '.join(unknown)}")


def parse_matches(where: str, raw: object) -> tuple[tuple[str, int], ...]:
    """A check's 'matches': a list of { pattern = "<regex>", count = <n> }."""
    if not isinstance(raw, list):
        raise SuiteError(f"{where}: 'matches' is a list of {{ pattern, count }} tables")
    out = []
    for item in raw:
        if not isinstance(item, dict) or set(item) != {"pattern", "count"}:
            raise SuiteError(f"{where}: each 'matches' entry is a table with exactly 'pattern' and 'count'")
        pattern, count = item["pattern"], item["count"]
        if not isinstance(pattern, str) or isinstance(count, bool) or not isinstance(count, int) or count < 0:
            raise SuiteError(f"{where}: 'matches' needs a string 'pattern' and a whole-number 'count' of 0 or more")
        try:
            re.compile(pattern)
        except re.error as bad:
            raise SuiteError(f"{where}: 'matches' pattern {pattern!r} is not a regex: {bad}")
        out.append((pattern, count))
    return tuple(out)


def count_matching_lines(text: str, pattern: str) -> int:
    """How many lines of 'text' hold a match of the regex 'pattern'."""
    rx = re.compile(pattern)
    return sum(1 for line in text.split("\n") if rx.search(line))


def load_group(group_dir: Path, codes: dict[str, int]) -> list[Scenario]:
    group = group_dir.name
    if group not in TIERS:
        raise SuiteError(
            f"{group_dir}: group {group!r} has no tier.\n"
            f"  Groups come from the table in compiler/c/doc/diagnostics/test-suite.md section 1;"
            f" add it there and in TIERS in {Path(__file__).name}."
        )
    toml_path = group_dir / "cases.toml"
    if not toml_path.exists():
        raise SuiteError(f"{group_dir}: no cases.toml")
    try:
        with toml_path.open("rb") as handle:
            data = tomllib.load(handle)
    except tomllib.TOMLDecodeError as broken:
        raise SuiteError(f"{toml_path}: {broken}") from None

    _require_keys(str(toml_path), data, {"support", "scenario"})
    support = {Path(name).stem for name in data.get("support", [])}
    tables = data.get("scenario", {})

    scenarios: list[Scenario] = []
    for name, table in tables.items():
        where = f"{toml_path}: [scenario.{name}]"
        _require_keys(where, table, SCENARIO_KEYS)
        if not name.startswith(group + "_"):
            raise SuiteError(f"{where}: scenario name must start with {group!r}_ (R2.11)")
        category = table.get("category")
        if category not in CATEGORIES:
            raise SuiteError(f"{where}: category must be one of {', '.join(CATEGORIES)}")

        # A driver scenario invokes conec without valid Cone source, so argv is
        # the whole input and there is no .cone file for R2.12 to require.
        source: Path | None = None
        argv: tuple[str, ...] = ()
        if category == "driver":
            if "argv" not in table:
                raise SuiteError(f"{where}: a 'driver' scenario needs argv (may be empty)")
            argv = tuple(str(a) for a in table["argv"])
            if "exit" not in table:
                raise SuiteError(
                    f"{where}: a 'driver' scenario needs an explicit exit status;"
                    f" asserting it is the whole category (R1.2)")
            if table.get("run"):
                raise SuiteError(
                    f"{where}: a 'driver' scenario takes its options from argv,"
                    f" so a [[run]] table would be silently ignored")
            stray = named_source(group_dir, name)
            if stray:
                raise SuiteError(f"{where}: a 'driver' scenario must have no {stray.name}")
        else:
            if "argv" in table:
                raise SuiteError(f"{where}: argv belongs to a 'driver' scenario only")
            source = named_source(group_dir, name)
            if source is None:
                raise SuiteError(
                    f"{where}: listed scenario has neither {name}.cone,"
                    f" {name}/{name}.cone nor {name}/{name}.conebuild (R2.12)")

        # Separate compilation: each source 'link' names is compiled on its own
        # and its object linked into the program, which is what a 'run'
        # scenario alone produces. The paths are relative to the scenario's
        # folder, so the package's sources live beside the program's.
        link: tuple[Path, ...] = ()
        if "link" in table:
            if category != "run":
                raise SuiteError(f"{where}: only a 'run' scenario links, so 'link' belongs to one")
            if source is None or source.parent.name != name:
                raise SuiteError(f"{where}: 'link' needs a folder scenario to hold what it names")
            link = tuple(source.parent / entry for entry in table["link"])
            for path in link:
                if not path.is_file():
                    raise SuiteError(f"{where}: 'link' names {path}, which does not exist")
                if path.stem == source.stem:
                    raise SuiteError(
                        f"{where}: 'link' names {path.name}, whose object would"
                        f" overwrite the scenario's own")

        linux_link = table.get("linux_link")
        if linux_link is not None and (linux_link not in LINUX_LINKS or category != "run"):
            raise SuiteError(f"{where}: 'linux_link' is one of {', '.join(LINUX_LINKS)}, on a 'run' scenario")

        link_options: tuple[str, ...] | None = None
        if "link_options" in table:
            if not link:
                raise SuiteError(f"{where}: 'link_options' are the options the 'link' sources are built with, so it needs 'link'")
            link_options = tuple(table["link_options"])

        # The round trip: a package 'link' builds writes its include file, which
        # must be the golden file pinned here, and the program's build
        # description names that golden file, so the program compiles against
        # exactly what the package generated
        includes: tuple[Path, ...] = ()
        if "include" in table:
            if not link:
                raise SuiteError(f"{where}: 'include' pins what a package 'link' builds generates, so it needs 'link'")
            includes = tuple(source.parent / entry for entry in table["include"])
            for path in includes:
                if path.stem not in {lib.stem for lib in link}:
                    raise SuiteError(
                        f"{where}: 'include' names {path.name}, and no entry of"
                        f" 'link' builds a package named {path.stem!r}")

        # 'exit' is the compiler's status; what the linked program returns is
        # asserted apart from it, and only a 'run' scenario runs a program
        if "program_exit" in table and category != "run":
            raise SuiteError(f"{where}: only a 'run' scenario runs a program, so 'program_exit' belongs to one")
        # A program that panics ends through the C library's 'abort', whose
        # status differs by platform, so it is written by name
        program_exit = table.get("program_exit", 0)
        if program_exit == "abort":
            program_exit = ABORT_STATUS
        elif not isinstance(program_exit, int):
            raise SuiteError(f"{where}: 'program_exit' is an integer, or \"abort\" for a program"
                             f" that panics")
        notes = table.get("notes", [])
        if "notes" in table and category != "reject":
            raise SuiteError(f"{where}: 'notes' pins lines of a rejection's output, and belongs to a 'reject' scenario")
        if not isinstance(notes, list) or not all(isinstance(n, str) for n in notes):
            raise SuiteError(f"{where}: 'notes' is a list of strings")
        no_notes = table.get("no_notes", [])
        if "no_notes" in table and category != "reject":
            raise SuiteError(f"{where}: 'no_notes' belongs to a 'reject' scenario")
        if not isinstance(no_notes, list) or not all(isinstance(n, str) for n in no_notes):
            raise SuiteError(f"{where}: 'no_notes' is a list of strings")
        stderr_mask = table.get("stderr_mask", [])
        if "stderr_mask" in table and category != "run":
            raise SuiteError(f"{where}: only a 'run' scenario's program writes stderr, so"
                             f" 'stderr_mask' belongs to one")
        if not isinstance(stderr_mask, list) or not all(isinstance(m, str) for m in stderr_mask):
            raise SuiteError(f"{where}: 'stderr_mask' is a list of regular expressions")
        for mask in stderr_mask:
            try:
                re.compile(mask)
            except re.error as exc:
                raise SuiteError(f"{where}: 'stderr_mask' {mask!r} is not a regular expression: {exc}")

        timeout = parse_timeout(where, table)
        compile_timeout = parse_timeout(where, table, "compile_timeout")

        # R2.10 names the total diagnostic count as recover's file-level
        # expectation. It asserts the count rather than each diagnostic, so
        # without it the scenario asserts nothing but the exit status.
        if category == "recover" and table.get("diagnostics") is None:
            raise SuiteError(f"{where}: a 'recover' scenario needs diagnostics = <count>")

        runs = tuple(
            RunSpec(entry.get("name", "default"), tuple(entry.get("options", [])),
                    parse_timeout(f"{where} run {entry.get('name', 'default')!r}", entry, "compile_timeout"),
                    _release_only(f"{where} run {entry.get('name', 'default')!r}", entry),
                    _cpus(f"{where} run {entry.get('name', 'default')!r}", entry))
            for entry in table.get("run", [])
        ) or (RunSpec("default", ()),)
        if len({r.name for r in runs}) != len(runs):
            raise SuiteError(f"{where}: two runs share a name")

        checks = []
        for entry in table.get("check", []):
            _require_keys(f"{where}.check", entry, {"name", "target", "contains", "excludes", "object", "within", "matches", "file", "hosts"})
            hosts = tuple(entry.get("hosts", []))
            for host in hosts:
                if host not in ("windows", "linux", "macos"):
                    raise SuiteError(f"{where}.check: 'hosts' names 'windows', 'linux' or 'macos', not {host!r}")
            if entry.get("target") not in ("llvmir", "preir", "symbols", "asm", "stdout", "meta", "trust", "layout", "spans", "docs", "file"):
                raise SuiteError(
                    f"{where}.check: target must be 'llvmir', 'preir', 'symbols', 'asm', 'meta', 'stdout', 'trust', 'layout', 'spans', 'docs' or 'file'")
            # 'file' names a file the compile wrote into the scenario's output folder
            if entry["target"] == "file":
                if not isinstance(entry.get("file"), str) or not entry["file"]:
                    raise SuiteError(f"{where}.check: a 'file' check names the file in its 'file' key")
                if "/" in entry["file"] or "\\" in entry["file"]:
                    raise SuiteError(f"{where}.check: 'file' is a name in the output folder, not a path")
                if "object" in entry or "within" in entry or entry.get("matches"):
                    raise SuiteError(f"{where}.check: a 'file' check takes only 'file', 'contains' and 'excludes'")
                if category not in ("compile", "run"):
                    raise SuiteError(f"{where}.check: a {category!r} scenario writes no file to check")
            elif "file" in entry:
                raise SuiteError(f"{where}.check: 'file' belongs to a check whose target is 'file'")
            # 'object' reads what a package the scenario links generated
            if "object" in entry:
                if entry["target"] == "stdout":
                    raise SuiteError(f"{where}.check: 'object' names a generated object, which has no stdout")
                if entry["target"] in ("trust", "layout", "spans", "docs"):
                    raise SuiteError(f"{where}.check: {entry['target']!r} reads the scenario's own report, not a linked object's")
                if entry["target"] == "asm":
                    raise SuiteError(f"{where}.check: 'asm' reads the scenario's own assembly, not a linked object's")
                if entry["object"] not in {path.stem for path in link}:
                    raise SuiteError(
                        f"{where}.check: 'object' names {entry['object']!r}, which is not the stem"
                        f" of an entry in the scenario's 'link'")
            if entry["target"] == "stdout" and category != "run":
                raise SuiteError(
                    f"{where}.check: only a 'run' scenario produces stdout to check")
            if entry["target"] in ("llvmir", "preir", "symbols", "asm", "trust", "layout", "spans", "docs") and category not in ("compile", "run"):
                raise SuiteError(
                    f"{where}.check: a {category!r} scenario reaches no code generation")
            matches = parse_matches(f"{where}.check", entry.get("matches", []))
            checks.append(Check(
                name=entry["name"],
                target=entry["target"],
                contains=tuple(entry.get("contains", [])),
                excludes=tuple(entry.get("excludes", [])),
                object=entry.get("object"),
                within=entry.get("within"),
                matches=matches,
                file=entry.get("file"),
                hosts=hosts,
            ))

        scenario = Scenario(
            group=group,
            tier=TIERS[group],
            name=name,
            category=category,
            description=table.get("description", ""),
            tags=tuple(table.get("tags", [])),
            source=source,
            diagnostics=table.get("diagnostics"),
            exit_code=table.get("exit", DEFAULT_EXIT.get(category, 0)),
            runs=runs,
            checks=tuple(checks),
            unlocated=tuple(table.get("unlocated", [])),
            argv=argv,
            link=link,
            link_options=link_options,
            linux_link=linux_link,
            release_only=_release_only(where, table),
            cpus=_cpus(where, table),
            on_demand_only=table.get("on_demand_only", False) is True,
            includes=includes,
            program_exit=program_exit,
            stderr_mask=tuple(stderr_mask),
            notes=tuple(notes),
            no_notes=tuple(no_notes),
            timeout=timeout,
            compile_timeout=compile_timeout,
            xfail=bool(table.get("xfail", False)),
        )
        if source is not None:
            # A support module's annotations belong to every scenario that pulls
            # it in, so an imported or included file asserts its own diagnostics
            # where they are reported rather than being unassertable (R2.12).
            # A folder source's other files are read the same way: the compiler
            # swept them into the same module, and each reports against itself.
            members = folder_files(source)
            scenario.annot_sources = (
                *members, *support_closure(members, group_dir, support))
            scenario.annotations = [a for file in scenario.annot_sources
                                    for a in parse_annotations(file, codes)]
            scenario.forbidden = [f for file in scenario.annot_sources
                                  for f in parse_forbidden(file)]
            if scenario.forbidden and category not in ("compile", "run", *ANNOTATABLE):
                first = scenario.forbidden[0]
                raise SuiteError(
                    f"{REPO / first.path}:{first.annot_line}: //~! needs a scenario"
                    f" that compiles a source for diagnostics; {name!r} is {category!r}")
            body = source.read_text(encoding="utf-8", errors="replace")
            scenario.last_line = count_lines(body)
            # compile and run may annotate a warning (code 3000 and up) and nothing
            # else: such a scenario is still a program meant to compile, and R3.2
            # then asserts its warnings exactly.
            if category in ("compile", "run"):
                bad = [a for a in scenario.annotations if a.code < 3000]
            elif category in ANNOTATABLE:
                bad = []
            else:
                bad = list(scenario.annotations)
            if bad:
                first = bad[0]
                raise SuiteError(
                    f"{REPO / first.path}:{first.annot_line}: only a"
                    f" {' or '.join(ANNOTATABLE)} scenario may carry //~"
                    f" annotations (a compile or run scenario only for a"
                    f" warning); {name!r} is {category!r}"
                )
        # A warn scenario that names no warning asserts nothing its category does
        # not already imply, which is the same hole R3.2 closes for compile.
        if category == "warn" and not scenario.annotations and not scenario.unlocated:
            raise SuiteError(
                f"{where}: a 'warn' scenario must name at least one warning,"
                f" as a //~ annotation or an [[unlocated]] entry")
        scenarios.append(scenario)

    # R2.12: a .cone file that is neither a listed scenario nor a listed support
    # module is an error, so a forgotten registration fails loudly. A folder is
    # registered the same way, under the name of the module it holds; the files
    # inside it are not, because the compiler's sweep is what finds them and
    # listing them would restate the thing under test.
    listed = {s.name for s in scenarios} | support
    for path in sorted(group_dir.glob("*.cone")):
        if path.stem not in listed:
            raise SuiteError(
                f"{path}: not listed in cases.toml as a scenario or a support"
                f" module (R2.12)"
            )
    for folder in sorted(p for p in group_dir.iterdir() if p.is_dir()):
        if folder.name not in listed:
            raise SuiteError(
                f"{folder}: a folder in a group directory holds one scenario or"
                f" one support module and is listed in cases.toml under its own"
                f" name, which {folder.name!r} is not (R2.12)"
            )
    return scenarios


def discover(codes: dict[str, int], selectors: list[str]) -> list[Scenario]:
    """Load every group, and decide how loudly to fail on a broken one.

    A group directory whose configuration will not load is a hard error for the
    full run — R2.12 exists so that a forgotten registration cannot sit unrun,
    and the full run is what happens before a merge. But it is the wrong answer
    while a group is being written: a directory that exists without its
    cases.toml yet is the normal state of work in progress, and it would
    otherwise block a run scoped to some entirely different group.

    So a broken group is fatal when nothing was selected, and fatal when it is
    what was selected. Otherwise it is reported and stepped over.
    """
    if not CASES.is_dir():
        raise SuiteError(f"no case directory at {CASES}")
    scenarios: list[Scenario] = []
    for group_dir in sorted(p for p in CASES.iterdir() if p.is_dir()):
        try:
            scenarios.extend(load_group(group_dir, codes))
        except SuiteError as broken:
            if not selectors or group_dir.name in selectors:
                raise
            print(f"warning: skipping group {group_dir.name}: {broken}\n",
                  file=sys.stderr)
    return sorted(scenarios, key=lambda s: s.sort_key)


def select(scenarios: list[Scenario], selectors: list[str]) -> list[Scenario]:
    if not selectors:
        return scenarios
    chosen: list[Scenario] = []
    unused = set(selectors)
    for scenario in scenarios:
        names = {scenario.group, scenario.name}
        names |= {f"tag:{t}" for t in scenario.tags}
        names |= {c.name for c in scenario.checks}
        hit = names & set(selectors)
        if hit:
            unused -= hit
            chosen.append(scenario)
    if unused:
        raise SuiteError(
            f"nothing matches {', '.join(sorted(unused))}\n"
            f"  a selector is a group, a scenario, a check name, or tag:<phase>"
        )
    return chosen


# ---------------------------------------------------------------------------
# Diff-driven selection (R2.5)
# ---------------------------------------------------------------------------
#
# Three obligations, in order: derive a selection from a diff, map it through a
# checked-in table, and report what it selected and why.
#
# The third is not decoration. A selection nobody can check is worse than no
# selection at all, because the green run it produces means something the reader
# cannot pin down -- and the thing it skipped is invisible by construction. So
# every changed path is printed beside the rule that claimed it and that rule's
# own justification, and a path no rule places widens the run to everything and
# says which path did it. Narrowing quietly is the failure mode; widening loudly
# is the feature.
#
# Nothing here selects anything itself. It produces a set of the selectors
# ``select`` already understands -- a group, or ``tag:<phase>`` -- and hands them
# to it, so a diff-derived run and a hand-typed one are the same run.

RULE_KEYS = {"path", "tags", "groups", "everything", "group-from-path", "why"}


@dataclass(frozen=True)
class Rule:
    """One path pattern from ``test/tags.toml`` and what it claims about it.

    A rule whose table entry listed several paths becomes one Rule per path, so
    a rule always has exactly one pattern to report and to measure specificity
    by. They share the one ``why``, which is what the report prints.
    """
    path: str
    prefix: bool            # written with a trailing '/', so it covers a subtree
    why: str
    tags: tuple[str, ...] = ()
    groups: tuple[str, ...] = ()
    everything: bool = False
    group_from_path: bool = False

    def matches(self, changed: str) -> bool:
        return changed.startswith(self.path) if self.prefix else changed == self.path

    @property
    def outcome(self) -> str:
        """What this rule selects, as one line of the report."""
        if self.everything:
            return "the whole suite"
        if self.group_from_path:
            return "the group each path names"
        named = [f"tag:{t}" for t in self.tags] + list(self.groups)
        return ", ".join(named) if named else "nothing"


def load_tag_map(path: Path) -> list[Rule]:
    """R2.5. Read the checked-in path-to-tag table, refusing a broken one.

    Validated eagerly, the way ``cases.toml`` is and for the same reason: a rule
    naming a phase that is not a phase, or a group with no directory, would
    otherwise surface as a selection that quietly missed something rather than
    as a mistake in the table.
    """
    if not path.exists():
        raise SuiteError(
            f"no path-to-tag table at {path.relative_to(REPO).as_posix()} (R2.5)\n"
            f"  --since maps a diff's paths through it, and there is no default"
            f" map: what a path can break is a claim about the compiler, not"
            f" something to guess at")
    try:
        with path.open("rb") as handle:
            data = tomllib.load(handle)
    except tomllib.TOMLDecodeError as broken:
        raise SuiteError(f"{path}: {broken}") from None

    _require_keys(str(path), data, {"rule"})
    rules: list[Rule] = []
    written: dict[str, str] = {}
    for index, table in enumerate(data.get("rule", []), start=1):
        where = f"{path}: [[rule]] #{index}"
        _require_keys(where, table, RULE_KEYS)

        why = table.get("why", "").strip()
        if not why:
            raise SuiteError(
                f"{where}: needs a 'why'. The runner prints it beside the"
                f" selection, which is what lets a reader disagree with it (R2.5)")

        # Exactly one outcome. 'everything' and 'group-from-path' are marks
        # rather than lists, so they cannot be combined with one or each other;
        # tags and groups may appear together, and an empty 'tags' is a real
        # outcome -- the claim that nothing in the corpus can see this path.
        marks = [key for key in ("everything", "group-from-path") if table.get(key)]
        listed = [key for key in ("tags", "groups") if key in table]
        if len(marks) > 1 or (marks and listed):
            raise SuiteError(
                f"{where}: {' and '.join(marks + listed)} are alternatives;"
                f" a rule has exactly one outcome")
        if not marks and not listed:
            raise SuiteError(
                f"{where}: needs an outcome -- tags, groups, everything, or"
                f" group-from-path. Write tags = [] to claim that no scenario"
                f" can observe a change here")

        tags = tuple(str(t) for t in table.get("tags", []))
        unknown = [t for t in tags if t not in PHASES]
        if unknown:
            raise SuiteError(
                f"{where}: {', '.join(unknown)} is not a pipeline phase."
                f" The tags a scenario may carry are {', '.join(PHASES)} (R2.4)")
        groups = tuple(str(g) for g in table.get("groups", []))
        unknown = [g for g in groups if g not in TIERS]
        if unknown:
            raise SuiteError(
                f"{where}: {', '.join(unknown)} is not a group. Groups come from"
                f" the table in compiler/c/doc/diagnostics/test-suite.md section 1")

        entry = table.get("path")
        patterns = [entry] if isinstance(entry, str) else list(entry or [])
        if not patterns:
            raise SuiteError(f"{where}: needs a 'path', or a list of them")
        for pattern in patterns:
            pattern = str(pattern)
            if pattern.startswith("/") or "\\" in pattern:
                raise SuiteError(
                    f"{where}: {pattern!r} must be repository-relative and use"
                    f" forward slashes, since that is how git names a path")
            if pattern in written:
                raise SuiteError(
                    f"{where}: {pattern!r} is already claimed by an earlier rule."
                    f" The most specific rule wins, so two rules for one path"
                    f" have no order to be resolved by")
            written[pattern] = why
            rules.append(Rule(
                path=pattern,
                prefix=pattern.endswith("/"),
                why=" ".join(why.split()),
                tags=tags,
                groups=groups,
                everything=bool(table.get("everything")),
                group_from_path=bool(table.get("group-from-path")),
            ))
    if not rules:
        raise SuiteError(f"{path}: no [[rule]] entries")
    return rules


def match_rule(changed: str, rules: list[Rule]) -> Rule | None:
    """The most specific rule covering a path: the longest pattern that matches.

    Longest-wins is what lets a rule for one file override the rule for its
    directory -- ``shared/error.h`` is not a ``shared/`` change -- without the
    table depending on the order its rows happen to be written in.
    """
    hits = [rule for rule in rules if rule.matches(changed)]
    return max(hits, key=lambda rule: len(rule.path)) if hits else None


# -- asking git -------------------------------------------------------------

def git(*args: str) -> str:
    """One read-only git command, or a SuiteError saying why there was none.

    R2.5 reads its diff out of git, so git being absent or the tree not being a
    repository is a fault in the run's configuration like any other, and reports
    as one rather than as a traceback out of subprocess.
    """
    try:
        done = run_limited(
            ["git", "-C", str(REPO), *args], SHORT,
            capture_output=True, text=True, errors="replace",
            stdin=subprocess.DEVNULL,
        )
    except RunTimeout as slow:
        raise SuiteError(str(slow)) from None
    except OSError as missing:
        raise SuiteError(
            f"cannot run git, which --since needs to read a diff: {missing}"
        ) from None
    if done.returncode != 0:
        raise SuiteError(
            f"git {' '.join(args)} failed with status {done.returncode}\n"
            + indent((done.stderr or done.stdout).strip() or "(no output)"))
    return done.stdout


def git_ok(*args: str) -> str | None:
    """The same, for a command that is allowed to have no answer.

    Used only where failure is information rather than a fault: a branch with no
    upstream is the ordinary state of a local or worktree branch, not an error.
    """
    try:
        return git(*args).strip() or None
    except SuiteError:
        return None


def check_repository() -> None:
    """R2.5 fails cleanly where there is nothing to ask."""
    try:
        git("rev-parse", "--git-dir")
    except SuiteError as broken:
        raise SuiteError(
            "--since derives its selection from a diff, and there is none here"
            " to read:\n" + indent(str(broken))) from None


def default_revision() -> tuple[str, str]:
    """What ``--since`` compares against by default, and the sentence saying so.

    The merge base with the branch's upstream is the right default where there
    is one: it is everything this branch changed, which is the question a
    pre-merge run asks. Plenty of branches have no upstream -- a worktree branch
    made locally usually does not -- so the fallback is HEAD, which asks the
    narrower question of what is uncommitted right now. The two answers differ,
    which is why the runner prints which one it took rather than leaving it to
    be inferred from the paths.
    """
    branch = git_ok("rev-parse", "--abbrev-ref", "HEAD") or "HEAD"
    upstream = git_ok("rev-parse", "--abbrev-ref", "--symbolic-full-name", "@{upstream}")
    if upstream:
        base = git_ok("merge-base", "HEAD", upstream)
        if base:
            return base, (f"the default: the merge base with {upstream}, which is"
                          f" {branch}'s upstream, so this is everything the branch"
                          f" changed")
    return "HEAD", (f"the default: {branch} has no upstream to take a merge base"
                    f" with, so this is the working tree's own uncommitted"
                    f" changes. Name a revision or a range to widen it")


def check_revision(revision: str) -> None:
    """Refuse a --since argument git cannot resolve, and say what it takes.

    ``--since`` takes an optional value, so ``--since core`` binds ``core`` as
    the revision rather than as the selector it looks like. Left to git that
    reports as an ambiguous-argument fatal about a word the user thinks of as a
    group name, which explains nothing; this says what the option wanted and
    where a selector goes instead.
    """
    for end in [part for part in re.split(r"\.{2,3}", revision) if part]:
        if git_ok("rev-parse", "--verify", "--quiet", f"{end}^{{commit}}") is None:
            raise SuiteError(
                f"--since {revision}: {end!r} is not a revision this repository"
                f" knows.\n"
                f"  --since takes a commit or a range -- HEAD, HEAD~1..HEAD, a"
                f" branch, a hash -- and\n"
                f"  defaults to one when given none. A group, a scenario or a"
                f" tag:<phase> is a\n"
                f"  selector, and is passed on its own without --since.")


def changed_paths(revision: str) -> tuple[list[str], str]:
    """The repository-relative paths a diff touched, and what was compared.

    A revision containing ``..`` is a range and is read as history: what those
    commits changed, and nothing about the working tree. Anything else is
    compared against the working tree, where uncommitted work lives -- including
    files git is not yet tracking, since a source file added and not yet staged
    is exactly the change a diff-driven run must not skip.
    """
    names = git("diff", "--name-only", revision).split("\n")
    if ".." in revision:
        scope = f"the commits in {revision}"
    else:
        names += git("ls-files", "--others", "--exclude-standard").split("\n")
        scope = f"the working tree against {revision}, untracked files included"
    return sorted({name.strip() for name in names if name.strip()}), scope


# -- deriving and reporting the selection ------------------------------------

@dataclass
class Selection:
    """What a diff selected, and everything needed to say why (R2.5)."""
    revision: str
    why_revision: str
    scope: str
    paths: list[str] = field(default_factory=list)
    claimed: list[tuple[Rule, list[str]]] = field(default_factory=list)
    # Paths the table does not place: no rule matched, or the one that did could
    # not derive a group from the path. Either way they widen the run.
    unplaced: list[str] = field(default_factory=list)
    selectors: list[str] = field(default_factory=list)
    widened: list[str] = field(default_factory=list)
    dropped: list[str] = field(default_factory=list)

    @property
    def whole_suite(self) -> bool:
        return bool(self.widened)


def derive_selection(revision: str) -> Selection:
    """Map a diff onto selectors ``select`` understands.

    ``revision`` empty means take the default. Nothing here touches the corpus:
    a selection is derived from paths and a table alone, so it can be printed
    before discovery and does not depend on which scenarios happen to exist.
    """
    check_repository()
    rules = load_tag_map(TAGS_TOML)
    if revision:
        why = "named on the command line"
        check_revision(revision)
    else:
        revision, why = default_revision()
    paths, scope = changed_paths(revision)
    found = Selection(revision=revision, why_revision=why, scope=scope, paths=paths)

    claimed: dict[Rule, list[str]] = {}
    for changed in paths:
        rule = match_rule(changed, rules)
        if rule is None:
            found.unplaced.append(changed)
        else:
            claimed.setdefault(rule, []).append(changed)

    chosen: list[str] = []
    for rule, matched in claimed.items():
        if rule.everything:
            found.widened.append(f"{rule.path} -- {rule.why}")
            continue
        if rule.group_from_path:
            for changed in matched:
                rest = changed[len(rule.path):].split("/")
                if len(rest) < 2:
                    found.unplaced.append(changed)
                else:
                    chosen.append(rest[0])
            continue
        chosen += [f"tag:{tag}" for tag in rule.tags] + list(rule.groups)

    if found.unplaced:
        found.unplaced.sort()
        found.widened.append(
            f"{len(found.unplaced)} changed path(s) that"
            f" {TAGS_TOML.relative_to(REPO).as_posix()} does not place. An"
            f" unmapped path is how a diff-driven run would quietly skip the"
            f" thing you were testing, so it runs everything instead")
    found.claimed = sorted(claimed.items(), key=lambda item: item[0].path)
    found.selectors = sorted(set(chosen))
    return found


def prune_selectors(found: Selection, scenarios: list[Scenario]) -> None:
    """Drop a derived selector the corpus does not currently carry.

    ``select`` refuses a selector that matches nothing, and rightly: one typed
    on the command line is a typo. One derived from the table is not. It means
    the table names a phase or a group no scenario carries yet, which is a fact
    about the corpus rather than a reason to abort a run -- so it is reported
    and dropped, and the rest of the selection still runs.
    """
    known: set[str] = set()
    for scenario in scenarios:
        known |= {scenario.group, scenario.name}
        known |= {f"tag:{tag}" for tag in scenario.tags}
        known |= {check.name for check in scenario.checks}
    found.dropped = [name for name in found.selectors if name not in known]
    found.selectors = [name for name in found.selectors if name in known]


def wrapped(text: str, prefix: str) -> str:
    return "\n".join(textwrap.wrap(
        " ".join(text.split()), width=78,
        initial_indent=prefix, subsequent_indent=prefix)) or prefix.rstrip()


def report_selection(found: Selection, chosen: list[Scenario], total: int) -> None:
    """R2.5's second half: what was selected, and why.

    Written to be argued with. Someone reading it should be able to say "yes,
    that is the right set" or "no, it missed X", which needs three things and
    not two: which revision, because a selection is only as good as the diff it
    came from; which rule claimed each changed path, together with the claim
    that rule makes; and what the result comes to in scenarios, by group, since
    a count alone does not say whether the right ones are in it.
    """
    table = TAGS_TOML.relative_to(REPO).as_posix()
    print("diff-driven selection (R2.5)")
    print(f"  since {found.revision}")
    print(wrapped(found.why_revision, "    "))
    print(f"  comparing {found.scope}")
    print(f"  {len(found.paths)} changed path(s), mapped through {table}")

    for rule, matched in found.claimed:
        pattern = rule.path + ("*" if rule.prefix else "")
        print(f"\n  {pattern}  ->  {rule.outcome}")
        for changed in matched:
            print(f"      {changed}")
        print(wrapped(rule.why, "      "))
    if found.unplaced:
        print("\n  (no rule)  ->  the whole suite")
        for changed in found.unplaced:
            print(f"      {changed}")
        print(wrapped(
            f"Nothing in {table} covers these, so what they could break is"
            f" unknown rather than nothing. Add a rule for each in the change"
            f" that introduces it.", "      "))
    if found.dropped:
        print(f"\n  dropped: {', '.join(found.dropped)}")
        print(wrapped(
            "The table names these, and no scenario in the corpus carries them"
            " yet. Reported rather than fatal, since a derived selector is the"
            " table's claim about the compiler and not a mistyped argument.",
            "      "))

    print()
    if found.whole_suite:
        print("  selected the whole suite, because:")
        for reason in found.widened:
            print(wrapped(reason, "      "))
    elif found.selectors:
        print(f"  selected {', '.join(found.selectors)}")
    else:
        print("  selected nothing.")
        print(wrapped(
            "Every changed path maps to a rule claiming no scenario can observe"
            " it, so there is nothing to run. That is the answer, not an"
            " oversight -- running everything here would say nothing about the"
            " change.", "      "))

    if not chosen:
        return
    counts: dict[str, int] = {}
    for scenario in chosen:
        counts[scenario.group] = counts.get(scenario.group, 0) + 1
    print(f"  running {len(chosen)} of {total} scenarios")
    print(wrapped(", ".join(f"{group} {count}" for group, count
                            in sorted(counts.items())), "      "))


# ---------------------------------------------------------------------------
# Toolchain
# ---------------------------------------------------------------------------

def default_conec() -> Path:
    """The repository's own build, where CLAUDE.md's build steps put it: build/x64-release, and on macOS
    (Apple silicon) build/arm64-release"""
    name = "conec.exe" if IS_WINDOWS else "conec"
    return REPO / "build" / ("arm64-release" if sys.platform == "darwin" else "x64-release") / name


def newest_source(root: Path, dirs=(Path("compiler") / "c",),
                  suffixes=(".c", ".h"), build_file: bool = True) -> tuple[float, Path | None]:
    newest, newest_path = 0.0, None
    for path in (p for d in dirs for p in (root / d).rglob("*")):
        if path.suffix in suffixes and path.is_file():
            stamp = path.stat().st_mtime
            if stamp > newest:
                newest, newest_path = stamp, path
    cmake_file = root / "CMakeLists.txt"
    if build_file and cmake_file.is_file() and cmake_file.stat().st_mtime > newest:
        newest, newest_path = cmake_file.stat().st_mtime, cmake_file
    return newest, newest_path


def vcvars_command(vcvars: str, rest: str) -> str:
    """cmd /c with a quoted batch path, as a single string.

    subprocess must not build this command line from a list: list2cmdline
    escapes the quotes around the batch path, and cmd then reports the whole
    quoted path as an unrecognised command. The doubled outer quote is cmd's own
    convention for a /c argument that itself contains quotes.
    """
    return f'cmd /c ""{vcvars}" >nul && {rest}"'


VCVARS_CACHE_FORMAT = 1
# Set by a scenario's caller or a test to see where the last environment came from: "cache" or "run"
VCVARS_SOURCE = [""]


def vcvars_timeout() -> int:
    """Seconds the one real run of vcvars64.bat may take: CONGO_VCVARS_TIMEOUT
    (a positive whole number, the name congo.py uses too), else 120."""
    raw = os.environ.get("CONGO_VCVARS_TIMEOUT", "").strip()
    return int(raw) if raw.isdigit() and int(raw) > 0 else 120


def vcvars_cache_path() -> Path:
    base = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
    return Path(base) / "cone" / "vcvars-env.json"


def vcvars_cache_key(vcvars: str) -> str:
    """The batch file's path and modification time, and the architecture it sets up
    (vcvars64.bat is x64)."""
    import hashlib
    stat = Path(vcvars).stat()
    text = f"format {VCVARS_CACHE_FORMAT}\nvcvars {os.path.normcase(vcvars)}\nmtime {stat.st_mtime_ns}\narch x64"
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def vcvars_changes(before: dict[str, str], after: dict[str, str]) -> dict[str, list[str]]:
    """What vcvars did to the environment: for each variable it changed, how. A value that
    ends with the old one (PATH, LIB: Visual Studio's folders in front) is kept as what
    went in front, so that the caller's own entries survive in whatever environment the
    cache is applied to; one that starts with it as what went behind; else the whole value."""
    changes: dict[str, list[str]] = {}
    for name, value in after.items():
        old = before.get(name)
        if old == value:
            continue
        if old and value.endswith(old):
            changes[name] = ["prepend", value[: len(value) - len(old)]]
        elif old and value.startswith(old):
            changes[name] = ["append", value[len(old):]]
        else:
            changes[name] = ["set", value]
    return changes


def vcvars_apply(base: dict[str, str], changes: dict[str, list[str]]) -> dict[str, str]:
    env = dict(base)
    for name, (how, text) in changes.items():
        old = env.get(name, "")
        env[name] = text + old if how == "prepend" else old + text if how == "append" else text
    return env


def vcvars_capture(vcvars: str) -> dict[str, str] | None:
    """One real run of vcvars64.bat and 'set', limited to CONGO_VCVARS_TIMEOUT seconds."""
    limit = vcvars_timeout()
    proc = subprocess.Popen(vcvars_command(vcvars, "set"), stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True, errors="replace")
    try:
        stdout, _ = proc.communicate(timeout=limit)
    except subprocess.TimeoutExpired:
        # Our own child and what it started, by the id Popen gave
        try:
            subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True, timeout=30)
        except subprocess.TimeoutExpired:
            pass
        try:
            proc.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            pass
        print(f"{vcvars} did not finish in {limit} s and was stopped "
              "(CONGO_VCVARS_TIMEOUT sets the limit, in seconds)", file=sys.stderr)
        return None
    if proc.returncode != 0:
        return None
    # Windows names are case-insensitive and os.environ holds them upper-cased, but 'set' prints each in the
    # spelling it has in the block ('Path' under a scheduled task): merge by the upper-cased name, or the old
    # PATH stays beside a new 'Path' and no Microsoft link.exe is found.
    env: dict[str, str] = {}
    for line in stdout.splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            env[key.upper() if IS_WINDOWS else key] = value
    return env


def vcvars_environment(vcvars: str) -> dict[str, str] | None:
    """The environment vcvars64.bat produces over this process's, from the cache file
    %LOCALAPPDATA%\\cone\\vcvars-env.json where it is current, else from one real run, kept
    for the next caller. Callers starting together take a lock file: one runs the batch file
    and the rest wait for what it writes (a lock older than the run's time limit is a dead
    caller's and is taken over). The file is written to a temporary name and renamed; a
    corrupt or stale one is made again. CONE_VCVARS_NOCACHE=1 runs the batch file whatever
    the file holds."""
    import json
    path = vcvars_cache_path()
    key = vcvars_cache_key(vcvars)
    base = dict(os.environ)
    use_cache = os.environ.get("CONE_VCVARS_NOCACHE") != "1"

    def cached() -> dict[str, str] | None:
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
            changes = data["changes"]
            if (data["key"] == key and isinstance(changes, dict)
                    and all(isinstance(v, list) and len(v) == 2 and v[0] in ("prepend", "append", "set")
                            and isinstance(v[1], str) for v in changes.values())):
                VCVARS_SOURCE[0] = "cache"
                return vcvars_apply(base, changes)
        except (OSError, ValueError, KeyError, TypeError):
            pass
        return None

    if use_cache:
        env = cached()
        if env is not None:
            return env
    lock = path.with_name(path.name + ".lock")
    stale = vcvars_timeout() + 20
    held = False
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        deadline = time.monotonic() + stale
        while True:
            try:
                os.close(os.open(lock, os.O_CREAT | os.O_EXCL | os.O_WRONLY))
                held = True
                break
            except FileExistsError:
                pass
            except OSError:
                break                       # no lock to be had: run it, as an uncached caller does
            if use_cache:
                env = cached()
                if env is not None:
                    return env
            try:
                if time.time() - lock.stat().st_mtime > stale:
                    lock.unlink(missing_ok=True)    # a dead caller's
                    continue
            except OSError:
                continue
            if time.monotonic() > deadline:
                break
            time.sleep(0.2)
        if held and use_cache:
            env = cached()                  # written while we waited for the lock
            if env is not None:
                return env
        return vcvars_run_and_keep(vcvars, path, key, base)
    finally:
        if held:
            lock.unlink(missing_ok=True)


def vcvars_run_and_keep(vcvars: str, path: Path, key: str, base: dict[str, str]) -> dict[str, str] | None:
    """The one real run, and its environment written to the cache file."""
    import json
    env = vcvars_capture(vcvars)
    VCVARS_SOURCE[0] = "run"
    if env is None:
        return None
    changes = vcvars_changes(base, env)
    partial = path.with_name(f"{path.name}.{os.getpid()}.partial")
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        partial.write_text(json.dumps({"format": VCVARS_CACHE_FORMAT, "key": key, "vcvars": vcvars,
                                       "changes": changes}, indent=1, sort_keys=True), encoding="utf-8")
        os.replace(partial, path)
    except OSError:
        partial.unlink(missing_ok=True)
    return vcvars_apply(base, changes)


def check_embedded_kernels(conec: Path) -> int:
    """packages/gpuwork/tests/kernels.cone embeds the SPIR-V conec makes of its
    kernels. Compile them again and compare (tests/kernels.py --check): 0 if the
    words are the same. A change to the kernels, or to how conec compiles them,
    fails until 'python packages/gpuwork/tests/kernels.py' is run. Windows only,
    where that test runs and its words are written."""
    if os.name != "nt":
        return 0
    tool = REPO / "packages" / "gpuwork" / "tests" / "kernels.py"
    done = run_limited([sys.executable, str(tool), "--check"], LONG, cwd=REPO,
                       env=dict(os.environ, CONEC=str(conec.resolve())),
                       capture_output=True, text=True)
    if done.returncode != 0:
        print(f"{done.stdout}{done.stderr}", end="")
    return done.returncode


def build_compiler(conec: Path) -> None:
    build_dir = conec.parent
    command: str | list[str] = ["cmake", "--build", str(build_dir)]
    if IS_WINDOWS:
        vcvars = find_vcvars()
        if vcvars:
            command = vcvars_command(vcvars, f'cmake --build "{build_dir}"')
    print(f"building: {command if isinstance(command, str) else ' '.join(command)}",
          flush=True)
    try:
        result = run_limited(command, BUILD, cwd=REPO)
    except RunTimeout as slow:
        raise SuiteError(f"compiler build failed: {slow}") from None
    if result.returncode != 0:
        raise SuiteError("compiler build failed")


def check_not_stale(conec: Path, conestd: Path, allow_stale: bool) -> None:
    """R1.1. A stale binary fails good sources in ways indistinguishable from a
    language regression, which is why this is a precondition and not a footnote:
    the binary checked in at build/x64-release/ once predated the overload work
    by a week and failed test/test.cone with 17 errors that looked exactly like
    a broken master.

    Each binary is checked against what it is built from: conec against the
    compiler's C, and conestd, the runtime the run scenarios link, against its
    own sources, Cone and C, and against conec, which compiles its Cone."""
    if not conec.exists():
        raise SuiteError(f"no compiler at {conec}; run with --build, or pass --conec")
    newest, path = newest_source(REPO)
    stale = conec if conec.stat().st_mtime < newest else None
    if stale is None and conestd.exists():
        newest, path = newest_source(REPO, CONESTD_SOURCE_DIRS, (".c", ".h", ".cone"), False)
        if conec.stat().st_mtime > newest:
            newest, path = conec.stat().st_mtime, conec
        if conestd.stat().st_mtime < newest:
            stale = conestd
    if stale is None:
        return
    shown = path.relative_to(REPO) if path and path.is_relative_to(REPO) else path
    message = (
        f"{stale} is older than {shown or 'a compiler source'}.\n"
        f"  A stale binary fails good sources in ways that look like a language\n"
        f"  regression (R1.1). Rebuild, or re-run with --build."
    )
    if not allow_stale:
        raise SuiteError(message)
    print(f"warning: {message}\n", file=sys.stderr)


def find_vcvars() -> str | None:
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) \
        / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if vswhere.exists():
        try:
            result = run_limited(
                [str(vswhere), "-latest", "-products", "*",
                 "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                 "-property", "installationPath"], SHORT,
                capture_output=True, text=True,
            )
        except RunTimeout as slow:
            raise SuiteError(str(slow)) from None
        root = result.stdout.strip().splitlines()
        if root:
            candidate = Path(root[0]) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
            if candidate.exists():
                return str(candidate)
    for edition in ("Community", "Professional", "Enterprise", "BuildTools"):
        candidate = Path(r"C:\Program Files\Microsoft Visual Studio\2022") / edition \
            / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
        if candidate.exists():
            return str(candidate)
    return None


# Long enough for a machine in a slow spell: 20 s was not, and every ``run``
# scenario of a gate's suite was skipped
LINK_PROBE_SECONDS = 120


class Linker:
    """Finds a linker once, and reports cleanly when there is none.

    R3.7: where no linker is available the ``run`` scenarios report skipped,
    visibly and distinctly from passed. On Windows ``link.exe`` needs the Visual
    Studio environment, so vcvars is sourced once and its environment reused
    rather than re-run per case. A run with such a skip does not exit 0 unless
    it was given ``--allow-no-link`` (no_link_status).
    """

    probe_seconds = LINK_PROBE_SECONDS

    def __init__(self, conestd: Path):
        self.conestd = conestd
        self.lock = threading.Lock()
        self.ready = False
        self.env: dict[str, str] | None = None
        self.tool: str | None = None
        self.reason: str | None = None

    def prepare(self) -> str | None:
        from shutil import which
        with self.lock:
            if self.ready:
                return self.reason
            self.ready = True
            if not self.conestd.exists():
                self.reason = f"no conestd library at {self.conestd}"
                return self.reason
            if IS_WINDOWS:
                self.env = self._vs_environment()
                if self.env is None:
                    self.reason = "no Visual Studio environment providing link.exe"
                    return self.reason
                # CreateProcess resolves the program against this process's PATH,
                # not the one being handed to the child, so the linker has to be
                # named absolutely out of the environment vcvars produced.
                self.tool = which("link.exe", path=self.env.get("PATH", ""))
                answer = (False if self.tool is None else
                          self._is_msvc_linker(self.tool, self.probe_seconds))
                if not answer:
                    self.tool = None
                    self.reason = (
                        f"link.exe /? did not answer within {self.probe_seconds} s, twice"
                        if answer is None else
                        "no Microsoft link.exe in the Visual Studio environment")
            else:
                self.tool = which("cc") or which("gcc")
                if self.tool is None:
                    self.reason = "no cc or gcc on PATH"
            return self.reason

    def _vs_environment(self) -> dict[str, str] | None:
        """The environment vcvars produces, or this one if it already links.

        vcvars is tried first and an inherited ``link.exe`` is trusted only after
        it identifies itself. Git for Windows ships a coreutils ``link.exe`` in
        its ``/usr/bin``, so a Git Bash shell has one on PATH that is not a
        linker at all; taking it on faith made every ``run`` scenario fail to
        link, and fail in a way that read as a compiler problem rather than a
        shell one.
        """
        vcvars = find_vcvars()
        if not vcvars:
            return dict(os.environ) if self._is_msvc_linker("link.exe") else None
        return vcvars_environment(vcvars)

    @staticmethod
    def _is_msvc_linker(tool: str | list[str],
                        limit: float = LINK_PROBE_SECONDS) -> bool | None:
        """Does this link.exe identify itself as Microsoft's? None if it did
        not answer in time.

        A timeout says something about the machine, not the linker, so it is
        tried once more. A banner is an answer and is not asked for again.
        A list is a command that stands in for link.exe (linker_selftest).

        A link.exe under a ``Microsoft Visual Studio`` folder is taken as
        Microsoft's without being run: inside a gate's process tree
        ``link.exe /?`` stalled at process start (row 1383). Any other
        link.exe (Git for Windows' coreutils one) still has to say so.
        """
        if (isinstance(tool, str)
                and any(part.lower() == "microsoft visual studio" for part in Path(tool).parts)
                and Path(tool).is_file()):
            return True
        argv = [tool] if isinstance(tool, str) else list(tool)
        for _ in range(2):
            try:
                banner = subprocess.run(
                    [*argv, "/?"], capture_output=True, text=True, errors="replace",
                    stdin=subprocess.DEVNULL, timeout=limit,
                )
            except subprocess.TimeoutExpired:
                continue
            except (OSError, subprocess.SubprocessError):
                return False
            return "Microsoft" in (banner.stdout + banner.stderr)
        return None

    def c_command(self, source: Path, obj: Path) -> list[str]:
        """Compile a scenario's C file to an object, optimized, against the C
        runtime the program links (/MD). Call only once prepare() succeeded."""
        from shutil import which
        if IS_WINDOWS:
            cl = which("cl.exe", path=self.env.get("PATH", "")) or "cl.exe"
            return [cl, "/nologo", "/c", "/O2", "/MD", f"/Fo{obj}", str(source)]
        return [self.tool, "-c", "-O2", "-o", str(obj), str(source)]

    def command(self, objs: list[Path], exe: Path) -> list[str]:
        """The program's object first, then any a scenario 'link's with it."""
        if IS_WINDOWS:
            # synchronization.lib: the sync package's futex (WaitOnAddress and
            # its wakes), which a scenario importing sync compiles in, as
            # Congo's own Windows link line adds it. An import library of the
            # Windows SDK, beside the C runtime's; a program that calls none
            # of it takes nothing from it.
            return [
                self.tool, "/NOLOGO", *map(str, objs), str(self.conestd), f"/OUT:{exe}",
                "/SUBSYSTEM:CONSOLE", "msvcrt.lib", "legacy_stdio_definitions.lib",
                "synchronization.lib",
            ]
        # -lpthread: the thread package's pthread_create; the C library holds
        # it since glibc 2.34, and older ones keep it in a library of its own
        # CONGO_LINK_EXTRA: files put on the link line after the program's objects, as congo's Linux link does (cnmalloc's
        # shim and package archive, row 550), so the suite can run with that allocator linked. -ldl: dlsym (conestd's
        # heap region, the actors runtime), in libc itself since glibc 2.34
        return [self.tool, *map(str, objs), *shlex.split(os.environ.get("CONGO_LINK_EXTRA", "")), str(self.conestd),
                "-o", str(exe), "-lm", "-lpthread", "-ldl"]


# ---------------------------------------------------------------------------
# Process execution
# ---------------------------------------------------------------------------

@dataclass
class Completed:
    code: int | None
    stdout: str
    stderr: str
    killed: str | None
    seconds: float


def expectation_file(source: Path, suffix: str) -> Path:
    """The file a ``run`` scenario's stdout (``.out``) or stderr (``.err``) is
    compared with on this host. It is ``name.out`` unless the scenario has a
    file of its own for this host, ``name.<host>.out`` (``windows``, ``linux``
    or ``macos``), which is for a value the C library spells differently on one
    platform, where the program cannot print the same on all."""
    own = source.with_suffix(f".{HOST_OS}{suffix}")
    return own if own.exists() else source.with_suffix(suffix)


def normalize(text: str) -> str:
    """R4.1. Git checks .out files out as CRLF on Windows while the repository
    holds LF, and there are no .gitattributes eol rules, so every comparison is
    line-ending agnostic."""
    return text.replace("\r\n", "\n").replace("\r", "\n")


SOURCE_LINE_RX = re.compile(r"\b([\w.-]+\.(?:cone|c|h|cpp|rs)):\d+(?::\d+)?")


def without_foreign_lines(text: str, source_dir: Path) -> str:
    """Stderr as a ``.err`` file is compared: the ``:LINE`` (and ``:COLUMN``) after
    a source file's name is dropped, unless that file is one of the scenario's
    own, a ``.cone`` file under its source's folder. A panic inside a library
    names a line of a file the test does not own, which an edit above it moves
    for no change of behaviour; the file name and the message stay compared
    exactly, and a line in the test's own file stays pinned, since a test of
    where a panic is reported is there to say where."""
    own = {f.name for f in source_dir.rglob("*.cone")}

    def drop(m: re.Match) -> str:
        return m.group(0) if m.group(1) in own else m.group(1)
    return SOURCE_LINE_RX.sub(drop, text)


def normalize_path(text: str) -> str:
    return text.replace("\\", "/")


def count_lines(text: str) -> int:
    """Lines in a source, counted the way a diagnostic's line number counts them."""
    return len(normalize(text).rstrip("\n").split("\n"))


TIME_RE = re.compile(r"Compile finished in [^ ]+ sec \(\d+ kb\)\.")


def normalize_stderr(text: str) -> str:
    """The success line carries elapsed seconds and kilobytes used, so it is not
    byte-stable. Nothing compares it literally today; this keeps it out of
    failure deltas so a diff shows the change rather than the clock (R4.1)."""
    return TIME_RE.sub("Compile finished in <t> sec (<n> kb).", text)


def remove_stale(path: Path) -> None:
    """Remove a file an earlier run left. Windows refuses to delete an
    executable while anything still holds it, and a program killed for its
    time can take a moment to let go of its image, or longer while Windows
    Error Reporting has it, so a refusal is retried for up to ten seconds."""
    deadline = time.monotonic() + 10
    while True:
        try:
            path.unlink()
            return
        except PermissionError:
            if time.monotonic() > deadline:
                raise
            time.sleep(0.05)


class Debuggee:
    """Windows only: a test program run as the runner's debuggee, so that its
    crash ends here rather than in Windows Error Reporting.

    A panic ends through the C library's 'abort', a fail-fast on Windows, and
    Windows hands every fail-fast (and every other crash) to WER, which holds
    the dying process, and its executable locked, while it collects a report.
    WER is one service for the whole machine: forty panics at once took up to
    1.5s each to exit, and a hundred and fifty up to 18s, so a loaded machine
    timed panicking scenarios out. Neither a job object's
    DIE_ON_UNHANDLED_EXCEPTION nor SetErrorMode keeps a fail-fast out of WER;
    a debugger does. A crash reaches the debugger as a second-chance
    exception before WER, and the runner ends the process there, with the
    exception's own code, which is the exit status Windows would have given
    it: 0xC0000409 for a panic. Everything else is passed on as no debugger
    would have seen it: first-chance exceptions to the program's handlers,
    the loader's breakpoint aside.

    Started under a debugger, a process gets Windows' checking debug heap,
    which stops it with STATUS_HEAP_CORRUPTION (0xC0000374) at a block
    written past its end, freed twice or used once freed, where the normal
    heap carries on: a miscompiled count or release is caught where it
    happens. The runner keeps it, removing _NO_DEBUG_HEAP should the
    environment set it; it costs the suite one or two seconds in twelve.

    The thread that started the process is the one that must wait for its
    debug events, which 'pump' does; until it does, the program is stopped.
    """

    DEBUG_ONLY_THIS_PROCESS = 0x2
    WITHOUT = ("_NO_DEBUG_HEAP",)
    EXCEPTION_DEBUG_EVENT, CREATE_PROCESS_DEBUG_EVENT = 1, 3
    EXIT_PROCESS_DEBUG_EVENT, LOAD_DLL_DEBUG_EVENT = 5, 6
    DBG_CONTINUE, DBG_EXCEPTION_NOT_HANDLED = 0x00010002, 0x80010001
    STATUS_BREAKPOINT = 0x80000003

    _kernel32 = None

    @classmethod
    def kernel32(cls):
        if cls._kernel32 is None:
            import ctypes
            from ctypes import wintypes as w

            class DebugEvent(ctypes.Structure):
                # DEBUG_EVENT: the union is read as words, at its 8-byte
                # alignment; an exception's code is the low half of word 0,
                # and dwFirstChance the low half of word 19, after the
                # 152-byte EXCEPTION_RECORD; a file handle is word 0
                _fields_ = [("code", w.DWORD), ("pid", w.DWORD), ("tid", w.DWORD),
                            ("u", ctypes.c_uint64 * 20)]

            k = ctypes.WinDLL("kernel32", use_last_error=True)
            k.WaitForDebugEvent.argtypes = [ctypes.POINTER(DebugEvent), w.DWORD]
            k.WaitForDebugEvent.restype = w.BOOL
            k.ContinueDebugEvent.argtypes = [w.DWORD, w.DWORD, w.DWORD]
            k.ContinueDebugEvent.restype = w.BOOL
            k.TerminateProcess.argtypes = [w.HANDLE, w.UINT]
            k.TerminateProcess.restype = w.BOOL
            k.CloseHandle.argtypes = [w.HANDLE]
            k.CloseHandle.restype = w.BOOL
            k.DebugEvent = DebugEvent
            cls._kernel32 = k
        return cls._kernel32

    def __init__(self, process: subprocess.Popen):
        self.process = process
        self.k = self.kernel32()
        self.event = self.k.DebugEvent()
        self.seen_breakpoint = False
        self.exited = False

    def pump(self, wait: float) -> bool:
        """Handle the debug events that come within wait seconds; whether
        the process has exited."""
        k, ev = self.k, self.event
        ms = max(0, int(wait * 1000))
        while not self.exited and k.WaitForDebugEvent(ev, ms):
            ms = 0
            status = self.DBG_CONTINUE
            if ev.code == self.EXCEPTION_DEBUG_EVENT:
                code = ev.u[0] & 0xFFFFFFFF
                first_chance = ev.u[19] & 0xFFFFFFFF
                if first_chance and code == self.STATUS_BREAKPOINT and not self.seen_breakpoint:
                    self.seen_breakpoint = True          # the loader's, for a debugger
                elif first_chance:
                    status = self.DBG_EXCEPTION_NOT_HANDLED
                elif not k.TerminateProcess(int(self.process._handle), code):
                    status = self.DBG_EXCEPTION_NOT_HANDLED
            elif ev.code in (self.CREATE_PROCESS_DEBUG_EVENT, self.LOAD_DLL_DEBUG_EVENT):
                if ev.u[0]:
                    k.CloseHandle(ev.u[0])               # the image's file, the debugger's to close
            elif ev.code == self.EXIT_PROCESS_DEBUG_EVENT:
                self.exited = True
            k.ContinueDebugEvent(ev.pid, ev.tid, status)
        return self.exited

    def finish(self) -> int:
        """Kill it, and let it go: its exit status."""
        self.process.kill()
        deadline = time.monotonic() + 10
        while not self.pump(0.05) and time.monotonic() < deadline:
            pass
        return self.process.wait()


def execute(cmd: list[str], cwd: Path, out_dir: Path, stem: str,
            timeout: float, max_bytes: int, env: dict | None = None,
            debuggee: bool = False) -> Completed:
    """Run one process with stdin from null and a wall-clock timeout (R1.3).

    The timeout is not optional. A malformed source can put the parser in a
    loop emitting unbounded output, so output volume is capped too: a 20-second
    unbounded write would otherwise fill a pipe buffer or a disk before the
    clock ran out.

    A test program runs as the runner's debuggee on Windows (debuggee=True),
    so that a crash, a panic's above all, ends at once (class Debuggee).
    """
    out_path = out_dir / f"{stem}.stdout"
    err_path = out_dir / f"{stem}.stderr"
    started = time.monotonic()
    killed = None
    debuggee = debuggee and IS_WINDOWS
    if debuggee:
        env = {k: v for k, v in (os.environ if env is None else env).items()
               if k.upper() not in Debuggee.WITHOUT}
    with out_path.open("wb") as out, err_path.open("wb") as err:
        process = subprocess.Popen(
            cmd, cwd=str(cwd), stdin=subprocess.DEVNULL,
            stdout=out, stderr=err, env=env,
            creationflags=Debuggee.DEBUG_ONLY_THIS_PROCESS if debuggee else 0,
        )
        debugger = Debuggee(process) if debuggee else None
        while True:
            if debugger:
                code = process.wait() if debugger.pump(0.01) else None
            else:
                code = process.poll()
            if code is not None:
                break
            if time.monotonic() - started > timeout:
                killed = f"timed out after {timeout:g}s"
            elif out_path.stat().st_size + err_path.stat().st_size > max_bytes:
                killed = f"produced more than {max_bytes // 1024} kb of output"
            if killed:
                if debugger:
                    code = debugger.finish()
                else:
                    kill_tree(process)
                    code = process.wait()
                break
            if not debugger:
                time.sleep(0.01)
    seconds = time.monotonic() - started

    def read(path: Path) -> str:
        data = path.read_bytes()[: max_bytes + 4096]
        return normalize(data.decode("utf-8", "replace"))

    return Completed(
        code=None if killed else code,
        stdout=read(out_path),
        stderr=read(err_path),
        killed=killed,
        seconds=seconds,
    )


# ---------------------------------------------------------------------------
# Running a case
# ---------------------------------------------------------------------------

PASS, FAIL, SKIP = "pass", "fail", "skip"

# A '--triple' names a back end, and an LLVM is built with only some of them
# (Windows' carries X86 and SPIR-V, not AArch64). conec then stops with error
# 1002 before anything about the case is known, so the run is skipped, not
# failed. Only this message is: any other 1002 stays a failure.
NO_BACKEND = re.compile(r'Error 1002: Could not create target: No available targets '
                        r'are compatible with triple "([^"]*)"')


def missing_backend(stderr: str) -> str | None:
    """The note for a skipped run when this conec's LLVM lacks the triple's
    back end, else None."""
    found = NO_BACKEND.search(stderr)
    return f"this conec's LLVM has no back end for {found.group(1)}" if found else None

# R3.8. An xfail case that fails is XFAIL, which is not a failure; one that
# passes is XPASS, which is. Reporting XFAIL as pass would lose the distinction
# the mark exists to make, and reporting XPASS as pass would let a fix land
# without anyone noticing the mark is now a lie.
XFAIL, XPASS = "xfail", "xpass"


@dataclass
class Result:
    scenario: Scenario
    run: RunSpec
    status: str
    seconds: float
    commands: list[str] = field(default_factory=list)
    problems: list[str] = field(default_factory=list)
    note: str = ""
    # Why there was no linker, when that is what skipped this run
    no_link: str = ""

    # What the run actually produced, kept rather than only asserted against,
    # because bless records it as the new expectation (R4.2). program_stdout
    # stays None unless the program linked and ran to completion, so a case
    # that never got that far cannot have its .out file blessed from nothing.
    compiled: Completed | None = None
    diagnostics: list[Diagnostic] = field(default_factory=list)
    program_stdout: str | None = None
    # A generated include file that differs from its golden file, by the golden
    # file's path: what bless records there
    generated: dict[Path, str] = field(default_factory=dict)

    @property
    def label(self) -> str:
        if self.run.name == "default":
            return self.scenario.name
        return f"{self.scenario.name}[{self.run.name}]"


def quote(cmd: list[str]) -> str:
    if IS_WINDOWS:
        return subprocess.list2cmdline(cmd)
    import shlex
    return shlex.join(cmd)


def object_extension(options: tuple[str, ...]) -> str:
    if "--wasm" in options:
        return "wasm"
    if any(o.startswith("--triple=spirv") for o in options):
        return "spv"
    return "obj" if IS_WINDOWS else "o"


# ---------------------------------------------------------------------------
# Symbols: the demangler, and the 'symbols' check target
# ---------------------------------------------------------------------------
#
# conec spells every Cone-to-Cone symbol as '_C' and a path (ir/name.c is the
# encoder; doc/design/names-and-namespaces.md "Symbols" is the standard). A
# 'symbols' check reads the pre-optimization .preir and asserts against one line
# per global symbol, each carrying the symbol's demangled reading rather than its
# bytes, so a check says 'Pt.get' where the IR says '_CNvNt2Pt3get'.
#
# The grammar, version 0:
#
#   symbol  = '_C' [version] ( path | 'Y' type path [ident] | 'L' path )
#             a fn or global; a vtable, or with a slot's ident the thunk filling
#             that slot; a vtable list
#   path    = 'C' ident                  a top module
#           | 'N' ('v'|'t') [path] ident a value / a type, nested in its owner;
#                                        no parent path when the owner is the root
#           | 'I' path {type} 'E'        an instance of a generic, with its type arguments
#   type    = basic-letter | path | 'T' {type} 'E' | 'F' [lifetimes] {type} 'E' type
#           | 'A' type decimal '_' | 'R' ident ident type | 'S' ident ident type
#           | 'V' ident ident path | 'P' type
#           | 'L' basic-letter decimal '_'   a number, the argument of a value parameter;
#                                        the letter is the number type's
#   lifetimes = 'G' {digit} '_'          what a signature's named lifetimes promise, where
#                                        that differs from the same signature unannotated
#   ident   = decimal ['_'] bytes        bytes all [A-Za-z0-9_]; '_' when they start with '_' or a digit
#           | 'u' decimal '_' bytes      punycode over that basic set, '_' the delimiter
#           | 'o' code                   an operator method name
#   decimal = '0' | [1-9][0-9]*
#
# A reference's two identifiers are its region and its permission; a borrowed
# reference has no region, spelled as the empty identifier '0'.

class DemangleError(Exception):
    pass


DEMANGLE_BASIC_TYPES = {
    "a": "i8", "s": "i16", "l": "i32", "x": "i64", "n": "i128",
    "h": "u8", "t": "u16", "m": "u32", "y": "u64", "o": "u128",
    "f": "f32", "d": "f64", "b": "bool", "u": "void", "i": "isize", "j": "usize",
    "w": "char",
}

# Itanium's codes where Itanium has the operator, Cone's own where it does not.
DEMANGLE_OPERATORS = {
    "pl": "+", "mi": "-", "ml": "*", "dv": "/", "rm": "%",
    "eq": "==", "ne": "!=", "lt": "<", "le": "<=", "gt": ">", "ge": ">=",
    "an": "&", "or": "|", "eo": "^", "ls": "<<", "rs": ">>", "nt": "!", "ng": "-",
    "ix": "[]", "cl": "()", "pp": "++", "mm": "--",
    "pL": "+=", "mI": "-=", "mL": "*=", "dV": "/=", "rM": "%=",
    "aN": "&=", "oR": "|=", "eO": "^=", "lS": "<<=", "rS": ">>=", "ss": "<=>",
    "la": "<-", "rx": "&[]", "pP": "+++", "mM": "---",
}

PUNY_ASCII_LIFT = 0x110000


def demangle_is_basic(ch: str) -> bool:
    return ch.isascii() and (ch.isalnum() or ch == "_")


def punycode_decode(text: str) -> str:
    """RFC 3492 decoding with '_' as the delimiter and [A-Za-z0-9_] as the basic
    set. A decoded code point above the Unicode range is a non-basic ASCII
    character the encoder lifted there, so that an identifier with only
    non-ASCII characters is spelled exactly as Rust v0 spells it."""
    def adapt(delta: int, numpoints: int, first: bool) -> int:
        delta = delta // 700 if first else delta // 2
        delta += delta // numpoints
        k = 0
        while delta > 455:
            delta //= 35
            k += 36
        return k + 36 * delta // (delta + 38)

    if "_" in text:
        basic, tail = text.rsplit("_", 1)
    else:
        basic, tail = "", text
    for ch in basic:
        if not demangle_is_basic(ch):
            raise DemangleError(f"punycode basic part holds {ch!r}")
    out = list(basic)
    n, i, bias, pos = 128, 0, 72, 0
    while pos < len(tail):
        oldi, w, k = i, 1, 36
        while True:
            if pos >= len(tail):
                raise DemangleError("punycode ends inside a delta")
            ch = tail[pos]
            pos += 1
            if "a" <= ch <= "z":
                digit = ord(ch) - ord("a")
            elif "0" <= ch <= "9":
                digit = ord(ch) - ord("0") + 26
            else:
                raise DemangleError(f"punycode digit {ch!r}")
            i += digit * w
            t = 1 if k <= bias else 26 if k >= bias + 26 else k - bias
            if digit < t:
                break
            w *= 36 - t
            k += 36
        bias = adapt(i - oldi, len(out) + 1, oldi == 0)
        n += i // (len(out) + 1)
        i %= len(out) + 1
        code = n - PUNY_ASCII_LIFT if n >= PUNY_ASCII_LIFT else n
        out.insert(i, chr(code))
        i += 1
    return "".join(out)


class Demangler:
    def __init__(self, text: str):
        self.text = text
        self.pos = 0

    def peek(self) -> str:
        return self.text[self.pos] if self.pos < len(self.text) else ""

    def take(self) -> str:
        ch = self.peek()
        if not ch:
            raise DemangleError("unexpected end of symbol")
        self.pos += 1
        return ch

    def expect(self, ch: str) -> None:
        got = self.take()
        if got != ch:
            raise DemangleError(f"expected {ch!r} at {self.pos - 1}, found {got!r}")

    def decimal(self) -> int:
        ch = self.take()
        if not ch.isdigit():
            raise DemangleError(f"expected a decimal at {self.pos - 1}, found {ch!r}")
        if ch == "0":
            return 0
        digits = ch
        while self.peek().isdigit():
            digits += self.take()
        return int(digits)

    def ident(self) -> str:
        ch = self.peek()
        if ch == "o":
            self.take()
            code = self.text[self.pos:self.pos + 2]
            if code not in DEMANGLE_OPERATORS:
                raise DemangleError(f"operator code {code!r} at {self.pos}")
            self.pos += 2
            return DEMANGLE_OPERATORS[code]
        puny = ch == "u"
        if puny:
            self.take()
        length = self.decimal()
        if puny:
            self.expect("_")
        elif self.peek() == "_":
            self.take()
        raw = self.text[self.pos:self.pos + length]
        if len(raw) != length:
            raise DemangleError(f"identifier of {length} bytes runs off the end")
        self.pos += length
        if puny:
            name = punycode_decode(raw)
        else:
            for c in raw:
                if not demangle_is_basic(c):
                    raise DemangleError(f"identifier holds {c!r} unencoded")
            name = raw
        # A name Cone source could only write in backticks is read back in them
        if any(c.isascii() and not demangle_is_basic(c) for c in name):
            return f"`{name}`"
        return name

    def path(self) -> str:
        ch = self.take()
        if ch == "C":
            return self.ident()
        if ch == "N":
            kind = self.take()
            if kind not in "vt":
                raise DemangleError(f"namespace {kind!r} at {self.pos - 1}")
            parent = self.path() if self.peek() in ("C", "N", "I") else ""
            name = self.ident()
            return f"{parent}.{name}" if parent else name
        if ch == "I":
            base = self.path()
            args = []
            while self.peek() != "E":
                args.append(self.type())
            self.take()
            return f"{base}[{','.join(args)}]"
        raise DemangleError(f"path cannot start with {ch!r} at {self.pos - 1}")

    # A reference after its letter, read as the source writes it: a borrowed
    # one, which names no region, as its sigil, the permission and the value
    # ('&mut i32'); a managed one as its region's type, 'Rc[mut, i32]'
    def reference(self, sigil: str, value, body: str = "{}") -> str:
        region = self.ident()
        perm = self.ident()
        target = body.format(value())
        return f"{region}[{perm}, {target}]" if region else f"{sigil}{perm} {target}"

    # An array after its 'A': its element type and its sizes, outermost first,
    # so a nested array reads as the one type it is, 'Array[i64, 2, 3]'
    def array_parts(self) -> tuple[str, list[int]]:
        if self.peek() == "A":
            self.take()
            elem, sizes = self.array_parts()
        else:
            elem, sizes = self.type(), []
        size = self.decimal()
        self.expect("_")
        return elem, [size] + sizes

    def type(self) -> str:
        ch = self.peek()
        if ch in DEMANGLE_BASIC_TYPES:
            self.take()
            return DEMANGLE_BASIC_TYPES[ch]
        if ch in ("C", "N", "I"):
            return self.path()
        self.take()
        if ch == "L":
            # A value parameter's argument: the number type's letter, then the value
            letter = self.take()
            if letter not in DEMANGLE_BASIC_TYPES:
                raise DemangleError(f"number type {letter!r} unknown at {self.pos - 1}")
            value = self.decimal()
            self.expect("_")
            return str(value)
        if ch == "T":
            elems = []
            while self.peek() != "E":
                elems.append(self.type())
            self.take()
            return f"({','.join(elems)})"
        if ch == "F":
            lifetimes = ""
            if self.peek() == "G":
                self.take()
                while self.peek() != "_":
                    lifetimes += self.take()
                self.take()
                lifetimes = f"'{lifetimes}"
            parms = []
            while self.peek() != "E":
                parms.append(self.type())
            self.take()
            ret = self.type()
            return f"fn{lifetimes}({','.join(parms)})" + ("" if ret == "void" else f" {ret}")
        if ch == "A":
            elem, sizes = self.array_parts()
            return f"Array[{elem}, {', '.join(str(size) for size in sizes)}]"
        if ch == "R":
            return self.reference("&", self.type)
        if ch == "S":
            # A slice is the borrow of the body of a run-time length: '&mut Array[i32]'
            return self.reference("&", self.type, "Array[{}]")
        if ch == "V":
            return self.reference("&<", self.path)
        if ch == "P":
            return "*" + self.type()
        raise DemangleError(f"type cannot start with {ch!r} at {self.pos - 1}")

    def symbol(self) -> str:
        self.expect("_")
        self.expect("C")
        if self.peek().isdigit():
            version = self.decimal()
            if version != 0:
                raise DemangleError(f"scheme version {version} is not one this demangler reads")
        ch = self.peek()
        if ch == "Y":
            self.take()
            impl = self.type()
            trait = self.path()
            # A slot's thunk: the type as the trait, then the slot's name
            if self.pos != len(self.text):
                reading = f"{impl} as {trait}.{self.ident()} (thunk)"
            else:
                reading = f"{impl} as {trait} (vtable)"
        elif ch == "L":
            self.take()
            reading = f"{self.path()} (vtable list)"
        else:
            reading = self.path()
        if self.pos != len(self.text):
            raise DemangleError(f"trailing {self.text[self.pos:]!r}")
        return reading


def demangle(symbol: str) -> str:
    """The reading of one LLVM global name. A name not spelled by the scheme
    -- 'main', a C name, 'string', 'anon' -- is its own reading. An encoded
    symbol is [A-Za-z0-9_] throughout, so a '.' in one can only start LLVM's
    uniquifying suffix, which is kept."""
    if not symbol.startswith("_C"):
        return symbol
    base, dot, suffix = symbol.partition(".")
    try:
        return Demangler(base).symbol() + dot + suffix
    except DemangleError as failure:
        return f"{symbol} (undemangled: {failure})"


# The worked examples the scheme was decided with. The demangler is checked
# against them before any case runs, so a grammar change that breaks a reading
# fails loudly rather than as a scattering of failed checks; the scenarios then
# check the encoder against the demangler on the symbols conec actually emits.
DEMANGLE_EXAMPLES = [
    ("plainPub", "plainPub"),
    ("main", "main"),
    ("counter", "counter"),
    ("_CNvC3sub5subFn", "sub.subFn"),
    ("_CNvC3sub9subGlobal", "sub.subGlobal"),
    ("_CNvNt2Pt3get", "Pt.get"),
    ("_CNvNtC3sub5SubPt3get", "sub.SubPt.get"),
    # D3: the '_' separator precedes bytes that begin with '_' or a digit, as
    # in v0, so '_hid' is '4__hid' (the decided table's '4_hid' is a slip)
    ("_CNvNtC3sub5SubPt4__hid", "sub.SubPt._hid"),
    ("_CNvNt2Pt3_1st", "Pt.1st"),
    ("_CINv4pickxE", "pick[i64]"),
    ("_CINvC4gsub4pickxE", "gsub.pick[i64]"),
    ("_CINvC4gsub4pickxxE", "gsub.pick[i64,i64]"),
    ("_CNvINt6HolderxE5tally", "Holder[i64].tally"),
    ("_CNvNt5Gauge7reading", "Gauge.reading"),
    ("_CNvNt6Bundleu11_drop_9b166b", "Bundle.`-drop`"),
    ("_CNvNt3Vecopl", "Vec.+"),
    ("_CNvNt4Listorx", "List.&[]"),
    ("_CYNt5GaugeNt5Meter", "Gauge as Meter (vtable)"),
    ("_CYNt3CarNt7Powered6thrust", "Car as Powered.thrust (thunk)"),
    ("_CLNt5Meter", "Meter (vtable list)"),
    ("_CINv4pickR3Uni3immlE", "pick[Uni[imm, i32]]"),
    ("_CINv4pickR02roNt6HolderE", "pick[&ro Holder]"),
    ("_CINv4pickS03mutlE", "pick[&mut Array[i32]]"),
    ("_CINv4pickV02roNt5MeterE", "pick[&<ro Meter]"),
    ("_CINv11passThroughTxxEE", "passThrough[(i64,i64)]"),
    ("_CINv11passThroughAx2_E", "passThrough[Array[i64, 2]]"),
    ("_CINv11passThroughAAx3_2_E", "passThrough[Array[i64, 2, 3]]"),
    ("_CINv11passThroughR02roFxExE", "passThrough[&ro fn(i64) i64]"),
    ("_CINv11passThroughFEuE", "passThrough[fn()]"),
    ("_CINv11passThroughR04opaqFG10_R02roxR02roxER02roxE", "passThrough[&opaq fn'10(&ro i64,&ro i64) &ro i64]"),
    ("_CINv11passThroughuE", "passThrough[void]"),
    ("_CINv3dotLj3_E", "dot[3]"),
    ("_CINv4fillxLj12_E", "fill[i64,12]"),
    ("_CINv11passThroughPhE", "passThrough[*u8]"),
    ("_CNvC1mu9_gre_6ka8i", "m.größe"),
    ("_CNvNt6Umlautu8_ab_eh24y", "Umlaut.`a b`"),
    ("_CNvNt6Umlautu8_bo32gvah", "Umlaut.`+ -`"),
    ("_CNvC3a_b1c", "a_b.c"),
    ("_CNvC1a3b_c", "a.b_c"),
    ("_CNvNtC5stdio8IOStream10__appendInt", "stdio.IOStream._appendInt"),
    ("_CNvC3sub5subFn.1", "sub.subFn.1"),
    ("abs", "abs"),
]


def demangle_selftest() -> None:
    """Every worked example reads as the scheme says it does; otherwise no
    'symbols' check can be trusted, so the run stops here."""
    wrong = []
    for symbol, reading in DEMANGLE_EXAMPLES:
        got = demangle(symbol)
        if got != reading:
            wrong.append(f"  {symbol}: read {got!r}, expected {reading!r}")
    if wrong:
        raise SuiteError("the demangler disagrees with the worked examples:\n" + "\n".join(wrong))


def matches_selftest() -> int:
    """A check's 'matches': the count is exact (too few and too many both fail),
    only 'within' lines are counted, and a malformed entry is refused.

    Returns how many checks ran. Runs before any case, like the others."""
    wrong = []
    ir = ("define internal void @f() {\n  store atomic i64 %v1, ptr %p1 release, align 8\n"
          "  store atomic i64 %v2, ptr %p2 release, align 8\n  store atomic i64 %v3, ptr %p3 monotonic, align 8\n}\n"
          "define internal void @g() {\n  store atomic i64 %v9, ptr %p9 release, align 8\n}\n")
    rel = r"store atomic i64 .* release"
    checks = 0
    for text, count in ((within_lines(ir, "define internal void @f("), 2),
                        (within_lines(ir, "define internal void @g("), 1),
                        (ir, 3)):
        checks += 1
        if count_matching_lines(text, rel) != count:
            wrong.append(f"  {rel!r} counted {count_matching_lines(text, rel)}, expected {count}")
    # The check's rule is equality, so a short and a long count both differ
    f_body = within_lines(ir, "define internal void @f(")
    for want, ok in ((2, True), (1, False), (3, False)):
        checks += 1
        if (count_matching_lines(f_body, rel) == want) != ok:
            wrong.append(f"  count {want} against two matching lines: expected {'a pass' if ok else 'a failure'}")
    checks += 1
    if parse_matches("t", [{"pattern": rel, "count": 6}]) != ((rel, 6),):
        wrong.append("  parse: a good entry was misread")
    for bad in ([{"pattern": rel}], [{"pattern": rel, "count": -1}], [{"pattern": rel, "count": True}],
                [{"pattern": "(", "count": 1}], [{"pattern": 3, "count": 1}], "x"):
        checks += 1
        try:
            parse_matches("t", bad)
        except SuiteError:
            pass
        else:
            wrong.append(f"  parse: accepted {bad!r}, expected a refusal")
    if wrong:
        raise SuiteError("'matches' disagrees with its worked examples:\n" + "\n".join(wrong))
    return checks


def forbidden_selftest() -> int:
    """``//~!``: read from source, absent text passes, present text is reported.

    Returns how many checks ran. Runs before any case, like the others.
    """
    import types

    wrong = []
    src = 'let x = 1\n//~! "does not declare"\nlet y = 2   //~! "a \\"q\\""\n//~!^^ "up"\n'
    got = forbidden_in_text(src, "t/x.cone", "selftest")
    want = [("does not declare", 2), ('a "q"', 3), ("up", 2)]
    if [(f.text, f.line) for f in got] != want:
        wrong.append(f"  parse: read {[(f.text, f.line) for f in got]!r}, expected {want!r}")
    for bad in ('//~! no quotes\n', '//~!^ "x" trailing\n', '//~!^^ "x"\n'):
        try:
            forbidden_in_text(bad, "t/x.cone", "selftest")
        except SuiteError:
            pass
        else:
            wrong.append(f"  parse: accepted {bad!r}, expected a refusal")
    forbid = forbidden_in_text('//~! "does not declare `is`"\n', "t/x.cone", "selftest")
    absent = Diagnostic(1, "no such method", "t/x.cone", 1, 1)
    present = Diagnostic(1, "T does not declare `is` here", "t/x.cone", 1, 1)
    elsewhere = Diagnostic(1, "T does not declare `is` here", "t/x.cone", 2, 1)
    other_file = Diagnostic(1, "T does not declare `is` here", "t/y.cone", 1, 1)
    if forbidden_hits(forbid, [absent, elsewhere, other_file]):
        wrong.append("  scenario with the text absent from its line was reported")
    if forbidden_hits(forbid, [absent, present]) != [(forbid[0], present)]:
        wrong.append("  scenario with the text present on its line was not reported")
    runner = types.SimpleNamespace(by_number={})
    scenario = types.SimpleNamespace(forbidden=forbid)
    for diags, status in (([absent], PASS), ([present], FAIL)):
        result = types.SimpleNamespace(status=PASS, problems=[])
        Runner.check_forbidden(runner, result, scenario, diags)
        if result.status != status:
            wrong.append(f"  runner: status {result.status!r} for {diags[0].message!r}, expected {status!r}")
    if wrong:
        raise SuiteError("the //~! annotation misbehaves:\n" + "\n".join(wrong))
    return 8


# The scenario 'timeout' key: what parse_timeout accepts, and the fragment of
# the message for each thing it refuses.
TIMEOUT_ACCEPTED = [(60, 60.0), (60.0, 60.0), (0.5, 0.5), (1, 1.0)]
TIMEOUT_REFUSED = [
    (True, "not a boolean"), (False, "not a boolean"), ("60", "not a string"),
    ([60], "not a list"), ({"s": 60}, "not a table"),
    (0, "positive number of seconds, not 0"), (0.0, "positive number of seconds, not 0"),
    (-1, "positive number of seconds, not -1"), (-0.5, "positive number of seconds, not -0.5"),
    (float("inf"), "finite number of seconds"), (float("-inf"), "finite number of seconds"),
    (float("nan"), "finite number of seconds"),
]
# (the scenario's key, an explicit --timeout) -> the limit each process gets
TIMEOUT_EFFECTIVE = [
    ((None, None), DEFAULT_TIMEOUT), ((None, 5.0), 5.0), ((None, 90.0), 90.0),
    ((60.0, None), 60.0), ((5.0, None), 5.0),
    ((60.0, 30.0), 60.0), ((60.0, 60.0), 60.0), ((60.0, 90.0), 90.0),
]


def msvc_path_selftest() -> int:
    """Row 1383: a link.exe under 'Microsoft Visual Studio' is accepted without
    running it; any other still goes through the banner check. Returns the checks run."""
    import tempfile
    import types
    from unittest import mock

    wrong = []
    checks = 0
    with tempfile.TemporaryDirectory(prefix="cone-linker-selftest-") as tmp:
        vs = Path(tmp) / "Microsoft Visual Studio" / "VC" / "bin"
        git = Path(tmp) / "Git" / "usr" / "bin"
        for d in (vs, git):
            d.mkdir(parents=True)
            (d / "link.exe").write_bytes(b"")
        calls = []

        def fake_run(cmd, **kw):
            calls.append(cmd)
            return types.SimpleNamespace(stdout="", stderr="")

        with mock.patch.object(subprocess, "run", fake_run):
            checks += 1
            if not Linker._is_msvc_linker(str(vs / "link.exe")) or calls:
                wrong.append("  a link.exe under 'Microsoft Visual Studio' was not accepted unrun")
            checks += 1
            if Linker._is_msvc_linker(str(git / "link.exe")) or len(calls) != 1:
                wrong.append("  a Git-style link.exe skipped the banner check")
    if wrong:
        raise SuiteError("linker selftest failed:\n" + "\n".join(wrong))
    return checks


def timeout_selftest() -> int:
    """The scenario 'timeout' key: accepted, refused, and the limit chosen.

    Returns how many checks ran. Like the demangler's, it runs before any case
    does, so a runner that mishandles the key stops as one fault rather than
    as a slow scenario timing out for no visible reason.
    """
    import tempfile
    import types

    wrong = []
    where = "selftest: [scenario.x]"
    if parse_timeout(where, {}) is not None:
        wrong.append("  no key: expected None")
    for value, expected in TIMEOUT_ACCEPTED:
        got = parse_timeout(where, {"timeout": value})
        if got != expected or not isinstance(got, float):
            wrong.append(f"  timeout = {value!r}: read {got!r}, expected {expected!r}")
    for value, fragment in TIMEOUT_REFUSED:
        try:
            got = parse_timeout(where, {"timeout": value})
        except SuiteError as refusal:
            if f"{where}: 'timeout' is" not in str(refusal) or fragment not in str(refusal):
                wrong.append(f"  timeout = {value!r}: refused as {str(refusal)!r}, expected {fragment!r}")
        else:
            wrong.append(f"  timeout = {value!r}: accepted as {got!r}, expected a refusal")
    for (key, command_line), expected in TIMEOUT_EFFECTIVE:
        got = effective_timeout(key, command_line)
        # Through the runner's own method, so its use of the pair is checked too
        via = Runner.timeout_for(types.SimpleNamespace(args=types.SimpleNamespace(timeout=command_line)),
                                 types.SimpleNamespace(timeout=key))
        if got != expected or via != expected:
            wrong.append(f"  key {key!r}, --timeout {command_line!r}: chose {got!r} (runner {via!r}),"
                         f" expected {expected!r}")

    # Through cases.toml itself: the key is in the schema, reaches the
    # scenario, and a bad one is refused by the loader with the scenario named.
    # The group is 'core' only to have a tier; the files are in a temporary folder.
    checks = 0
    with tempfile.TemporaryDirectory(prefix="cone-timeout-selftest-") as tmp:
        group = Path(tmp) / "core"
        group.mkdir()
        (group / "core_slow.cone").write_text("fn main() {}\n", encoding="utf-8")

        def load(body: str):
            (group / "cases.toml").write_text(
                "[scenario.core_slow]\ncategory = \"compile\"\n" + body, encoding="utf-8")
            return load_group(group, {})

        checks += 1
        if load("")[0].timeout is not None:
            wrong.append("  cases.toml without a key: timeout is not None")
        for body, expected in (("timeout = 60\n", 60.0), ("timeout = 2.5\n", 2.5)):
            checks += 1
            if load(body)[0].timeout != expected:
                wrong.append(f"  cases.toml {body.strip()!r}: scenario.timeout is not {expected!r}")
        for body, fragment in (
                ("timeout = 0\n", "positive number of seconds"),
                ("timeout = -3\n", "positive number of seconds"),
                ("timeout = \"60\"\n", "not a string"),
                ("timeout = true\n", "not a boolean"),
                ("timeout = [60]\n", "not a list"),
                ("timeout = inf\n", "finite number of seconds")):
            checks += 1
            try:
                load(body)
            except SuiteError as refusal:
                if "[scenario.core_slow]: 'timeout' is" not in str(refusal) or fragment not in str(refusal):
                    wrong.append(f"  cases.toml {body.strip()!r}: refused as {str(refusal)!r}")
            else:
                wrong.append(f"  cases.toml {body.strip()!r}: accepted, expected a refusal")
        # Every category runs a process, so each takes the key
        for category, before, after in (
                ("compile", "", ""), ("run", "", ""), ("reject", "", ""),
                ("recover", "diagnostics = 1\n", ""),
                ("warn", "", "[[scenario.core_slow.unlocated]]\ncode = \"ErrorX\"\n")):
            checks += 1
            (group / "cases.toml").write_text(
                f"[scenario.core_slow]\ncategory = \"{category}\"\n{before}timeout = 7\n{after}",
                encoding="utf-8")
            if load_group(group, {})[0].timeout != 7.0:
                wrong.append(f"  category {category}: timeout = 7 did not reach the scenario")
        checks += 1
        (group / "core_slow.cone").unlink()
        (group / "cases.toml").write_text(
            "[scenario.core_driver]\ncategory = \"driver\"\nargv = []\nexit = 0\ntimeout = 7\n", encoding="utf-8")
        if load_group(group, {})[0].timeout != 7.0:
            wrong.append("  category driver: timeout = 7 did not reach the scenario")

        # 'compile_timeout': read as 'timeout' is, on the scenario and on a run entry
        (group / "core_slow.cone").write_text("fn main() {}\n", encoding="utf-8")

        def load_c(body: str, run: str = ""):
            (group / "cases.toml").write_text(
                "[scenario.core_slow]\ncategory = \"run\"\n" + body + run, encoding="utf-8")
            return load_group(group, {})[0]

        checks += 1
        got = load_c("")
        if got.compile_timeout is not None or got.runs[0].compile_timeout is not None:
            wrong.append("  cases.toml without 'compile_timeout': not None")
        checks += 1
        got = load_c("compile_timeout = 60\n")
        if got.compile_timeout != 60.0 or got.timeout is not None:
            wrong.append(f"  cases.toml 'compile_timeout = 60': read {got.compile_timeout!r}"
                         f" (timeout {got.timeout!r})")
        checks += 1
        got = load_c("", "[[scenario.core_slow.run]]\nname = \"a\"\ncompile_timeout = 45\n"
                         "[[scenario.core_slow.run]]\nname = \"b\"\n")
        if [r.compile_timeout for r in got.runs] != [45.0, None] or got.compile_timeout is not None:
            wrong.append(f"  a run entry's 'compile_timeout': read {[r.compile_timeout for r in got.runs]!r}")
        for body, run, fragment in (
                ("compile_timeout = 0\n", "", "[scenario.core_slow]: 'compile_timeout' is a positive"),
                ("compile_timeout = \"60\"\n", "", "'compile_timeout' is a number of seconds, not a string"),
                ("compile_timeout = inf\n", "", "'compile_timeout' is a finite"),
                ("", "[[scenario.core_slow.run]]\nname = \"a\"\ncompile_timeout = -1\n",
                 "run 'a': 'compile_timeout' is a positive")):
            checks += 1
            try:
                load_c(body, run)
            except SuiteError as refusal:
                if fragment not in str(refusal):
                    wrong.append(f"  compile_timeout {body.strip()!r}{run!r}: refused as {str(refusal)!r}")
            else:
                wrong.append(f"  compile_timeout {body.strip()!r}{run!r}: accepted, expected a refusal")
    # (scenario key, run key, scenario 'timeout', --timeout, --compile-timeout) -> the compiler's limit
    for (skey, rkey, stimeout, general, explicit), expected in (
            ((None, None, None, None, None), DEFAULT_TIMEOUT),
            ((60.0, None, None, None, None), 60.0),
            ((60.0, 90.0, None, None, None), 90.0),
            ((None, 90.0, None, None, None), 90.0),
            ((60.0, None, None, 5.0, None), 60.0),
            ((60.0, None, None, 5.0, 30.0), 60.0),
            ((60.0, None, None, None, 120.0), 120.0),
            ((60.0, None, 8.0, None, None), 60.0),
            ((60.0, None, 90.0, None, None), 90.0),   # the key never lowers the compiler's limit
            ((None, None, 8.0, None, None), 8.0),
            ((None, None, None, None, 120.0), 120.0)):
        checks += 1
        runner = types.SimpleNamespace(
            args=types.SimpleNamespace(timeout=general, compile_timeout=explicit),
            timeout_for=lambda sc: Runner.timeout_for(
                types.SimpleNamespace(args=types.SimpleNamespace(timeout=general)), sc))
        via = Runner.compile_timeout_for(runner, types.SimpleNamespace(timeout=stimeout, compile_timeout=skey),
                                         types.SimpleNamespace(compile_timeout=rkey))
        if via != expected:
            wrong.append(f"  compile_timeout key {skey!r}, run key {rkey!r}, timeout {stimeout!r},"
                         f" --timeout {general!r}, --compile-timeout {explicit!r}: chose {via!r},"
                         f" expected {expected!r}")
        # the program's own limit is not touched by any of it
        if runner.timeout_for(types.SimpleNamespace(timeout=stimeout)) != effective_timeout(stimeout, general):
            wrong.append("  the program's limit moved with compile_timeout")

    if wrong:
        raise SuiteError("the scenario 'timeout' key misbehaves:\n" + "\n".join(wrong))
    return (1 + len(TIMEOUT_ACCEPTED) + len(TIMEOUT_REFUSED) + len(TIMEOUT_EFFECTIVE) + checks)


# What LLVM prints between 'define'/'declare' (or a global's '=') and the type:
# linkage, preemption, visibility, storage class, thread locality, address
# significance, and a calling convention. Everything else starts the type.
LLVM_SYMBOL_WORDS = {
    "private", "internal", "available_externally", "linkonce", "weak", "common",
    "appending", "extern_weak", "linkonce_odr", "weak_odr", "external",
    "dso_local", "dso_preemptable", "default", "hidden", "protected",
    "dllimport", "dllexport", "thread_local", "unnamed_addr", "local_unnamed_addr",
    "externally_initialized",
}

SYMBOL_NAME = r'@("(?:[^"\\]|\\.)*"|[-A-Za-z$._0-9]+)'
SYMBOL_FUNCTION = re.compile(r"^(define|declare)\s+(.*?)" + SYMBOL_NAME + r"\(")
SYMBOL_GLOBAL = re.compile(r"^" + SYMBOL_NAME + r"\s*=\s*(.*?)\b(global|constant)\b")
SYMBOL_COMDAT_DEF = re.compile(r"^\$" + SYMBOL_NAME[1:] + r"\s*=\s*comdat\s+(\w+)")
SYMBOL_COMDAT_USE = re.compile(r"\bcomdat\b(?:\(\$(\"(?:[^\"\\]|\\.)*\"|[^)]*)\))?")


def symbol_words(text: str) -> list[str]:
    """The leading keywords of a symbol line, in LLVM's order."""
    words = []
    tokens = text.split()
    while tokens:
        token = tokens[0]
        if token in LLVM_SYMBOL_WORDS or token.endswith("cc"):
            words.append(tokens.pop(0))
        elif token == "cc" and len(tokens) > 1 and tokens[1].isdigit():
            words.append(f"cc {tokens[1]}")
            del tokens[:2]
        else:
            break
    return words


def symbol_lines(ir: str) -> list[str]:
    """One line per global symbol of an LLVM IR dump: the kind, the linkage and
    visibility words as LLVM prints them, the demangled name, then
    'comdat <kind>' for a symbol that leads one."""
    comdats = {}
    for line in ir.split("\n"):
        found = SYMBOL_COMDAT_DEF.match(line)
        if found:
            comdats[found.group(1).strip('"')] = found.group(2)

    lines = []
    for line in ir.split("\n"):
        found = SYMBOL_FUNCTION.match(line)
        if found:
            kind, words, name = found.group(1), symbol_words(found.group(2)), found.group(3)
            tail = line[line.rfind(")") + 1:]
        else:
            found = SYMBOL_GLOBAL.match(line)
            if not found:
                continue
            name, words, kind = found.group(1), symbol_words(found.group(2)), found.group(3)
            if "external" in words:
                words.remove("external")
                kind = "external " + kind
            tail = line[found.end():]
        name = name.strip('"')
        parts = [kind, *words, demangle(name)]
        comdat = SYMBOL_COMDAT_USE.search(tail)
        if comdat:
            leader = (comdat.group(1) or name).strip('"')
            parts += ["comdat", comdats.get(leader, "?")]
        lines.append(" ".join(parts))
    return lines


COMDAT_PART = re.compile(r",? comdat(?: (?:nodeduplicate|any|exactmatch|largest|samesize))?(?=[ {,)]|$)")
COMDAT_DEFINITION = re.compile(r"^\$\S+ = comdat\b")


def host_needle(needle: str, target: str, options: tuple[str, ...] | None = None) -> str | None:
    """What a 'contains' needle asks of the IR of a compile with these options
    (the target's object format decides, see ``target_has_comdats``). Checks spell a symbol as
    an object format with COMDATs reads: 'define internal f comdat nodeduplicate'
    for a function that is its own unit of discard, 'comdat any' for an instance
    the linker may merge, '$f = comdat nodeduplicate' for the COMDAT itself. Mach-O
    has none: conec writes no COMDAT for an Apple target, and what makes a symbol
    discardable there is its linkage (an 'internal' or 'linkonce_odr' definition is
    a symbol of its own) with the assembler's '.subsections_via_symbols', which
    the macOS 'asm' checks pin. So a host without COMDATs asks for the rest of the
    needle: the kind, the linkage and the name stay exactly as written, so a
    definition lost, or one whose linkage changed, is still caught. A needle that
    asks only for a COMDAT is dropped (None). In a 'symbols' check the COMDAT
    ends its line, so a needle that ends with one ends its line without it:
    'define internal f' does not read 'define internal f2'."""
    if target_has_comdats(options):
        return needle
    if COMDAT_DEFINITION.match(needle):
        return None
    stripped = COMDAT_PART.sub("", needle)
    if not stripped.strip():
        return None
    last = None
    for last in COMDAT_PART.finditer(needle):
        pass
    if target == "symbols" and last is not None and last.end() == len(needle):
        stripped += "\n"
    return stripped


class Runner:
    def __init__(self, args, codes: dict[str, int], linker: Linker):
        self.args = args
        self.codes = codes
        self.by_number = {value: name for name, value in codes.items()}
        self.conec = args.conec
        self.linker = linker
        self.out_root = REPO / "build" / "testrun"

    def lto_for(self, scenario: Scenario, spec: RunSpec) -> bool:
        """Whether --lto builds this scenario: a run scenario of the default
        optimised native build, its linked packages too. Its object checks
        (optimised IR, assembly) need the ordinary build and still get it.
        A run that names --lto among its options is built so, whatever the
        command line says."""
        if scenario.category != "run":
            return False
        if "--lto" in spec.options:
            return True
        if not self.args.lto or self.args.debug:
            return False
        skipped = {"--debug", "-d", "--wasm", "--library", "-l"}
        for options in (spec.options, scenario.link_options or ()):
            if any(o in skipped or o.startswith("--triple") for o in options):
                return False
        # A debug build description among them: its object is a native one the
        # ThinLTO link cannot see the calls of, so the build is not uniform
        for source in (scenario.source, *scenario.link):
            if source.suffix == ".conebuild" and re.search(
                    r"^build:\s*debug", source.read_text(encoding="utf-8"), re.M):
                return False
        return True

    def debug_forced(self, spec: RunSpec) -> bool:
        """Whether --debug is added to this run's compiles: under --debug, a run
        whose options do not already name a debug build. Its optimised-IR and
        assembly checks are skipped, as under --lto: the optimiser is off, so
        the post-optimisation dump is not optimised."""
        return bool(self.args.debug) and "--debug" not in spec.options and "-d" not in spec.options

    def timeout_for(self, scenario: Scenario) -> float:
        """Every process the scenario starts (a linked package's compile, its
        own compile, the link, the program) gets this many seconds."""
        return effective_timeout(scenario.timeout, self.args.timeout)

    def compile_timeout_for(self, scenario: Scenario, spec: RunSpec) -> float:
        """Every compiler process (conec) of one run gets this many seconds;
        the C compile of a linked source, the link and the program keep
        timeout_for."""
        explicit = self.args.compile_timeout
        return compile_limit(scenario.compile_timeout, spec.compile_timeout,
                             self.timeout_for(scenario),
                             self.args.timeout if explicit is None else explicit)

    def run(self, scenario: Scenario, spec: RunSpec) -> Result:
        # A fault in the runner fails its own case rather than the whole run, so
        # one bad case still leaves the other results readable.
        try:
            result = self._run(scenario, spec)
        except Exception:                                  # noqa: BLE001
            import traceback
            result = Result(scenario, spec, FAIL, 0.0,
                            problems=["the runner itself failed:\n"
                                      + indent(traceback.format_exc())])
        return expected_failure(result)

    def _run(self, scenario: Scenario, spec: RunSpec) -> Result:
        started = time.monotonic()

        # R1.4: output filenames derive from the source basename and the IR dump
        # from the program root, so two cases sharing a basename would collide
        # in a shared directory. Each run gets its own.
        out_dir = self.out_root / scenario.group / f"{scenario.name}__{spec.name}"
        out_dir.mkdir(parents=True, exist_ok=True)
        for stale in out_dir.iterdir():
            if stale.is_file():
                remove_stale(stale)

        if scenario.category == "driver":
            return self.run_driver(scenario, spec, out_dir, started)

        result = Result(scenario, spec, PASS, 0.0)
        if scenario.linux_link and HOST_OS != "linux":
            result.status = SKIP
            result.note = "linux_link: pins the Linux linker's behaviour"
            result.seconds = time.monotonic() - started
            return result
        if self.args.debug and (scenario.release_only or spec.release_only):
            result.status = SKIP
            result.note = "release_only: its expectation is a release build's"
            result.seconds = time.monotonic() - started
            return result
        for cpus in (scenario.cpus, spec.cpus):
            if cpus and HOST_CPU not in cpus:
                result.status = SKIP
                result.note = f"cpus: for {', '.join(cpus)}, this host is {HOST_CPU}"
                result.seconds = time.monotonic() - started
                return result
        if self.args.allmethods and scenario.on_demand_only:
            result.status = SKIP
            result.note = "on_demand_only: it expects an unused method not to be made"
            result.seconds = time.monotonic() - started
            return result
        options = list(spec.options)
        use_debug = self.debug_forced(spec)
        if use_debug:
            options.append("--debug")
        if self.args.allmethods and "--allmethods" not in options:
            options.append("--allmethods")
        if scenario.category in ("compile", "run"):
            options += ["--checktree", "--verify"]        # R3.3
        elif scenario.category in ("reject", "recover", "warn"):
            # --checktree everywhere a compile happens, not only where it
            # succeeds. Its subject is a phase that reports a bad program and
            # returns leaving a node with no type or no body, so a scenario that
            # provokes a diagnostic is the one that exercises it and a clean
            # compile is the one that cannot. --verify is not added: there is no
            # module to verify when generation never ran.
            options.append("--checktree")
        if any(c.target in ("llvmir", "preir", "symbols") for c in scenario.checks):
            options.append("--llvmir")
        if any(c.target == "asm" for c in scenario.checks):
            options.append("--asm")
        if any(c.target == "meta" for c in scenario.checks):
            options.append("--meta-ir")
        use_lto = self.lto_for(scenario, spec)
        if use_lto and "--lto" not in options:
            options.append("--lto")

        out_rel = out_dir.relative_to(REPO).as_posix()

        # What the program links against is compiled first, each on its own, to
        # an object beside the program's. A failure here is the scenario's.
        for lib in scenario.link:
            lib_rel = lib.relative_to(REPO).as_posix()
            if lib.suffix == ".c":
                # C code the program calls, or that calls it: compiled by the
                # platform's C compiler, whose calling convention is the one
                # a C-named function must meet
                reason = self.linker.prepare()
                if reason:
                    result.status = SKIP
                    result.note = f"not compiled: {reason}"
                    result.no_link = reason
                    result.seconds = time.monotonic() - started
                    return result
                lib_cmd = self.linker.c_command(
                    lib, out_dir / f"{lib.stem}.{object_extension(spec.options)}")
                result.commands.append(quote(lib_cmd))
                built = execute(lib_cmd, REPO, out_dir, f"cc-{lib.stem}",
                                self.timeout_for(scenario), self.args.max_output, env=self.linker.env)
                if built.killed or built.code != 0:
                    result.status = FAIL
                    result.problems.append(
                        f"compiling {lib_rel}, which the scenario links, "
                        + (f"was {built.killed}" if built.killed else f"exited {built.code}")
                        + "\n" + indent(built.stdout + built.stderr))
                    result.seconds = time.monotonic() - started
                    return result
                continue
            lib_options = spec.options if scenario.link_options is None else scenario.link_options
            if self.lto_for(scenario, spec) and "--lto" not in lib_options:
                lib_options = [*lib_options, "--lto"]
            if use_debug and "--debug" not in lib_options and "-d" not in lib_options:
                lib_options = [*lib_options, "--debug"]
            if self.args.allmethods and "--allmethods" not in lib_options:
                lib_options = [*lib_options, "--allmethods"]
            lib_cmd = [str(self.conec), *lib_options, "--checktree", "--verify",
                       "-o", out_rel, lib_rel]
            if any(c.object == lib.stem for c in scenario.checks):
                lib_cmd.insert(-3, "--llvmir")
            result.commands.append(quote(lib_cmd))
            built = execute(lib_cmd, REPO, out_dir, f"conec-{lib.stem}",
                            self.compile_timeout_for(scenario, spec), self.args.max_output)
            absent = not built.killed and built.code != 0 and missing_backend(built.stderr)
            if absent:
                result.status = SKIP
                result.note = absent
                result.seconds = time.monotonic() - started
                return result
            if built.killed or built.code != 0 or parse_diagnostics(built.stderr):
                result.status = FAIL
                result.problems.append(
                    f"compiling {lib_rel}, which the scenario links, "
                    + (f"was {built.killed}" if built.killed else f"exited {built.code}")
                    + ("\n" + indent(normalize_stderr(built.stderr)) if built.stderr.strip() else ""))
                result.seconds = time.monotonic() - started
                return result

            # The package's generated include file, <package>.cone beside its
            # object, is the golden file what follows compiles against, or the
            # round trip is not tested: a difference fails here, before anything
            # is compiled against a file its package no longer generates
            for golden in (g for g in scenario.includes if g.stem == lib.stem):
                generated = out_dir / f"{lib.stem}.cone"
                if not generated.exists():
                    result.status = FAIL
                    result.problems.append(f"compiling {lib_rel} generated no include file {generated.name}")
                    continue
                text = normalize(generated.read_text(encoding="utf-8"))
                expected = normalize(golden.read_text(encoding="utf-8")) if golden.exists() else ""
                if text != expected:
                    result.status = FAIL
                    result.generated[golden] = text
                    result.problems.append(
                        f"the include file compiling {lib_rel} generated is not "
                        + golden.relative_to(REPO).as_posix() + " (bless records it):\n"
                        + indent(delta(expected.split("\n"), text.split("\n"),
                                       golden.name, "generated")))
            if result.status != PASS:
                result.seconds = time.monotonic() - started
                return result

        cmd = [str(self.conec), *options, "-o", out_rel, scenario.source_rel]
        result.commands.append(quote(cmd))
        compiled = execute(cmd, REPO, out_dir, "conec",
                           self.compile_timeout_for(scenario, spec), self.args.max_output)
        result.compiled = compiled
        if self.args.diag_json_check and not compiled.killed:
            self.check_diag_json(result, cmd, compiled, out_dir, scenario)

        if compiled.killed:
            result.status = FAIL
            result.problems.append(f"compiler {compiled.killed}")
            result.seconds = time.monotonic() - started
            return result
        absent = compiled.code != 0 and missing_backend(compiled.stderr)
        if absent:
            result.status = SKIP
            result.note = absent
            result.seconds = time.monotonic() - started
            return result

        diagnostics = parse_diagnostics(compiled.stderr)
        result.diagnostics = diagnostics
        self.check_exit(result, scenario, compiled)
        if scenario.category == "reject":
            self.check_rejection(result, scenario, diagnostics)
            # The lines under a diagnostic that are no diagnostic of their own -- which pass of a
            # '#each' it was in -- are pinned by the text they must contain
            for note in scenario.notes:
                if note not in compiled.stderr:
                    result.status = FAIL
                    result.problems.append(f"the compiler's output lacks the note {note!r}")
            for note in scenario.no_notes:
                if note in compiled.stderr:
                    result.status = FAIL
                    result.problems.append(f"the compiler's output has the note {note!r}, which it must not")
        elif scenario.category == "warn":
            self.check_warning(result, scenario, diagnostics)
        elif scenario.category == "recover":
            self.check_recovery(result, scenario, diagnostics)
        else:
            self.check_clean(result, scenario, diagnostics, out_dir, spec)

        # LLVM IR and symbol checks are asserted before linking, so they still
        # run on a machine with no linker where the run scenarios themselves
        # skip (R3.7).
        if result.status == PASS:
            # Under --lto the optimised IR is a pre-link pipeline's and there is
            # no assembly: those two are pinned by the ordinary run of the case
            if not use_lto and not use_debug:
                self.check_artifacts(result, scenario, out_dir, "llvmir", spec.options)
            self.check_artifacts(result, scenario, out_dir, "preir", spec.options)
            self.check_artifacts(result, scenario, out_dir, "symbols", spec.options)
            if not use_lto and not use_debug:
                self.check_artifacts(result, scenario, out_dir, "asm", spec.options)
            self.check_artifacts(result, scenario, out_dir, "meta")
            self.check_artifacts(result, scenario, out_dir, "file")
            # 'trust': what --report-trust prints for the same source, from a
            # run of its own because the option generates no code
            if any(c.target == "trust" for c in scenario.checks):
                trust_cmd = [str(self.conec), *spec.options, "--report-trust", "-o", out_rel, scenario.source_rel]
                result.commands.append(quote(trust_cmd))
                trust = execute(trust_cmd, REPO, out_dir, "conec-trust",
                                self.compile_timeout_for(scenario, spec), self.args.max_output)
                if trust.killed or trust.code != 0:
                    result.status = FAIL
                    result.problems.append("--report-trust "
                                           + (f"was {trust.killed}" if trust.killed else f"exited {trust.code}")
                                           + "\n" + indent(trust.stdout + trust.stderr))
                else:
                    (out_dir / f"{scenario.source.stem}.trust").write_text(trust.stdout, encoding="utf-8")
                    self.check_artifacts(result, scenario, out_dir, "trust")
            # 'layout': what --layout prints (sizes, offsets, padding), from a run of its own
            if any(c.target == "layout" for c in scenario.checks):
                layout_cmd = [str(self.conec), *spec.options, "--layout", "-o", out_rel, scenario.source_rel]
                result.commands.append(quote(layout_cmd))
                layout = execute(layout_cmd, REPO, out_dir, "conec-layout",
                                 self.compile_timeout_for(scenario, spec), self.args.max_output)
                if layout.killed or layout.code != 0:
                    result.status = FAIL
                    result.problems.append("--layout "
                                           + (f"was {layout.killed}" if layout.killed else f"exited {layout.code}")
                                           + "\n" + indent(layout.stdout + layout.stderr))
                else:
                    (out_dir / f"{scenario.source.stem}.layout").write_text(layout.stdout, encoding="utf-8")
                    self.check_artifacts(result, scenario, out_dir, "layout")
            # 'spans': what --spans prints (each declaration's place and the comment run above it), from a run of its own
            if any(c.target == "spans" for c in scenario.checks):
                spans_cmd = [str(self.conec), *spec.options, "--spans", "-o", out_rel, scenario.source_rel]
                result.commands.append(quote(spans_cmd))
                spans = execute(spans_cmd, REPO, out_dir, "conec-spans",
                                self.compile_timeout_for(scenario, spec), self.args.max_output)
                if spans.killed or spans.code != 0:
                    result.status = FAIL
                    result.problems.append("--spans "
                                           + (f"was {spans.killed}" if spans.killed else f"exited {spans.code}")
                                           + "\n" + indent(spans.stdout + spans.stderr))
                else:
                    (out_dir / f"{scenario.source.stem}.spans").write_text(spans.stdout, encoding="utf-8")
                    self.check_artifacts(result, scenario, out_dir, "spans")
            # 'docs': the JSON conec --docs prints (the doc comments and each item's place), from a run of its own
            if any(c.target == "docs" for c in scenario.checks):
                docs_cmd = [str(self.conec), *spec.options, "--docs", "-o", out_rel, scenario.source_rel]
                result.commands.append(quote(docs_cmd))
                docs = execute(docs_cmd, REPO, out_dir, "conec-docs",
                               self.compile_timeout_for(scenario, spec), self.args.max_output)
                if docs.killed or docs.code != 0:
                    result.status = FAIL
                    result.problems.append("--docs "
                                           + (f"was {docs.killed}" if docs.killed else f"exited {docs.code}")
                                           + "\n" + indent(docs.stdout + docs.stderr))
                else:
                    (out_dir / f"{scenario.source.stem}.docs").write_text(docs.stdout, encoding="utf-8")
                    self.check_artifacts(result, scenario, out_dir, "docs")
        if result.status == PASS and scenario.category == "run":
            self.link_and_run(result, scenario, spec, out_dir)
            if result.status == PASS:
                self.check_artifacts(result, scenario, out_dir, "stdout")

        result.seconds = time.monotonic() - started
        return result

    # -- assertions ---------------------------------------------------------

    def check_diag_json(self, result: Result, cmd: list[str], compiled: Completed,
                        out_dir: Path, scenario: Scenario) -> None:
        """--diag-json-check: the same compile under --diag-format json reports what text did."""
        import json
        jcmd = [cmd[0], "--diag-format", "json", *cmd[1:]]
        result.commands.append(quote(jcmd))
        done = execute(jcmd, REPO, out_dir, "conec-json",
                       self.compile_timeout_for(scenario, result.run), self.args.max_output)
        problems: list[str] = []
        if done.killed:
            problems.append(f"--diag-format json: compiler {done.killed}")
        else:
            if done.code != compiled.code:
                problems.append(f"--diag-format json: exit {done.code}, text mode {compiled.code}")
            counted = errors = warnings = 0
            summaries = stops = 0
            for line in done.stderr.splitlines():
                if not line.strip():
                    continue
                try:
                    rec = json.loads(line)
                except ValueError:
                    problems.append(f"--diag-format json: not JSON: {line[:200]!r}")
                    continue
                if "summary" in rec:
                    summaries += 1
                elif rec.get("code") is None:
                    stops += 1      # a stop with no number (errorExit): text mode has no header for it, and no summary follows
                    continue
                elif rec.get("severity") == "error":
                    errors += 1
                elif rec.get("severity") == "warning":
                    warnings += 1
            text = sum(1 for l in compiled.stderr.split("\n") if DIAG_RE.match(l))
            if not problems and errors + warnings != text:
                problems.append(f"--diag-format json: {errors + warnings} records, text mode {text} diagnostics")
            if not problems and summaries != (0 if stops else 1):
                problems.append(f"--diag-format json: {summaries} summary records")
        if problems:
            result.status = FAIL
            result.problems.extend(problems[:5])

    def check_exit(self, result: Result, scenario: Scenario, compiled: Completed) -> None:
        """R1.2. Matched exactly against the taxonomy in error.h. Accepting
        'nonzero' would score a mistyped fixture path (ExitNF) and a Windows
        access violation as correct rejections."""
        expected = scenario.exit_code
        if compiled.code == expected:
            return
        result.status = FAIL
        actual = EXIT_NAMES.get(compiled.code, "not in the ErrorCode taxonomy")
        result.problems.append(
            f"exit status {compiled.code} ({actual}), expected "
            f"{expected} ({EXIT_NAMES.get(expected, '?')})"
        )
        if compiled.stderr.strip():
            result.problems.append("stderr:\n" + indent(normalize_stderr(compiled.stderr)))

    def check_clean(self, result: Result, scenario: Scenario,
                    diagnostics: list[Diagnostic], out_dir: Path, spec: RunSpec) -> None:
        """R3.2. compile and run require no diagnostics and explicitly zero
        warnings: warnings do not fail a compile on their own, so an unasserted
        warning count is silently ignorable. A warning the source annotates with
        //~ where it is reported is expected, and asserted exactly as a warn
        scenario's are; any other fails."""
        errors = [d for d in diagnostics if not d.is_warning]
        warnings = [d for d in diagnostics if d.is_warning]
        if errors:
            result.status = FAIL
            result.problems.append("errors, where the category expects none:\n" + indent(
                "\n".join(d.describe(self.by_number) for d in errors)))
        located = [d for d in warnings if d.line is not None]
        missing, extra = match_diagnostics(scenario.annotations, located)
        extra += [d for d in warnings if d.line is None]
        self.report_missing(result, missing, scenario.source_rel)
        self.check_forbidden(result, scenario, diagnostics)
        if extra:
            result.status = FAIL
            result.problems.append("warnings, where the category expects zero:\n" + indent(
                "\n".join(d.describe(self.by_number) for d in extra)))
        obj = out_dir / f"{scenario.source.stem}.{object_extension(spec.options)}"
        # (A described build of a debug program writes an object even so). A
        # compile run that names --lto itself writes bitcode as a run does
        lto = "--lto" in spec.options or self.lto_for(scenario, spec)
        if lto and obj.with_suffix(".bc").exists():
            obj = obj.with_suffix(".bc")
        if result.status == PASS and not obj.exists():
            result.status = FAIL
            result.problems.append(f"no object file emitted at {obj.name}")

    def claim_unlocated(self, result: Result, scenario: Scenario,
                        unlocated: list[Diagnostic]) -> list[Diagnostic]:
        """R2.10. Pair the cases.toml ``unlocated`` entries against what
        ``errorMsg`` printed with no source location, and return the leftovers.
        A declared entry that was not produced fails here; what the caller does
        with the leftovers is the category's business."""
        leftover = list(unlocated)
        for want in scenario.unlocated:
            code = self.codes.get(want.get("code"))
            # A diagnostic in an imported package's file is claimed only by an
            # entry that names that file (``path``, the end of its path); one
            # that names none claims only what has no file of a package
            def same_file(d: Diagnostic) -> bool:
                path = normalize_path(d.path) if d.path else ""
                if "/packages/" not in path:
                    return "path" not in want
                return "path" in want and path.endswith(normalize_path(want["path"]))
            hit = next((d for d in leftover
                        if d.code == code and want.get("message", "") in d.message
                        and same_file(d)), None)
            if hit:
                leftover.remove(hit)
            else:
                result.status = FAIL
                result.problems.append(
                    f"expected unlocated {want.get('code')} "
                    f"\"{want.get('message', '')}\", which was not produced")
        return leftover

    def check_forbidden(self, result: Result, scenario: Scenario,
                        diagnostics: list[Diagnostic]) -> None:
        """``//~!``: fail for each diagnostic that contains text forbidden on its line."""
        hits = forbidden_hits(scenario.forbidden, [d for d in diagnostics if d.line is not None])
        if hits:
            result.status = FAIL
            result.problems.append("diagnostics containing text a //~! forbids:\n" + indent(
                "\n".join(f"{f.describe()}: {d.describe(self.by_number)}" for f, d in hits)))

    def report_missing(self, result: Result, missing: list[Annotation],
                       source_rel: str = "") -> None:
        """R3.5. A case separates primary diagnostics from the follow-on ones
        that exist only as consequences, so a recovery change that drops a
        consequent reads differently from one that drops the cause.

        An annotation written in a support module is named by its file, so a
        failure says where the expectation lives rather than implying it sits
        in the scenario's own source."""
        if not missing:
            return
        result.status = FAIL
        primary = [a for a in missing if not a.follow_on]
        consequent = [a for a in missing if a.follow_on]
        if primary:
            result.problems.append("expected primary diagnostics, not produced:\n"
                                   + indent("\n".join(a.describe_in(source_rel) for a in primary)))
        if consequent:
            result.problems.append("expected follow-on diagnostics, not produced:\n"
                                   + indent("\n".join(a.describe_in(source_rel) for a in consequent)))

    def check_rejection(self, result: Result, scenario: Scenario,
                        diagnostics: list[Diagnostic]) -> None:
        """R3.4/R3.5. Every annotated diagnostic matched by code and location,
        and no unannotated ones."""
        # A diagnostic located in a file the compile wrote -- a generated
        # include file that failed its self-check -- has no source to be
        # annotated in, so it is matched as an unlocated one is
        generated = self.out_root.relative_to(REPO).as_posix() + "/"
        # Nor can one in a package the scenario imports (core's own function a
        # kernel reaches): an [[unlocated]] entry names its code and message
        def in_output(d: Diagnostic) -> bool:
            if d.path is None:
                return False
            path = normalize_path(d.path)
            return path.startswith(generated) or "/packages/" in path
        located = [d for d in diagnostics if d.line is not None and not in_output(d)]
        unlocated = [d for d in diagnostics if d.line is None or in_output(d)]
        missing, extra = match_diagnostics(scenario.annotations, located)
        extra += self.claim_unlocated(result, scenario, unlocated)

        self.report_missing(result, missing, scenario.source_rel)
        self.check_forbidden(result, scenario, diagnostics)
        if extra:
            result.status = FAIL
            result.problems.append("produced, but not annotated:\n" + indent(
                "\n".join(d.describe(self.by_number) for d in extra)))

        if scenario.diagnostics is not None and len(diagnostics) != scenario.diagnostics:
            result.status = FAIL
            result.problems.append(
                f"{len(diagnostics)} diagnostics, but cases.toml declares "
                f"diagnostics = {scenario.diagnostics}")

    def check_warning(self, result: Result, scenario: Scenario,
                      diagnostics: list[Diagnostic]) -> None:
        """The warn row of the category table in compiler/c/doc/diagnostics/test-suite.md section 4:
        exit 0 (check_exit), the annotated warnings present, no unannotated ones,
        and no errors.

        Located warnings use the same //~ mechanism as reject, because a warning
        is the same enum printed in the same format, and the criterion is the
        same too. warn is the only category that permits a warning at all --
        compile and run require explicitly zero (R3.2) -- so a warn scenario is
        the single place in the suite where a newly introduced spurious warning
        could sit unnoticed. Tolerating unannotated ones would leave that hole
        covered only by an author remembering to write a `diagnostics` count,
        which is exactly the silently-ignorable failure R3.2 exists to close.
        """
        errors = [d for d in diagnostics if not d.is_warning]
        if errors:
            result.status = FAIL
            result.problems.append("errors, where the category expects none:\n" + indent(
                "\n".join(d.describe(self.by_number) for d in errors)))

        warnings = [d for d in diagnostics if d.is_warning]
        located = [d for d in warnings if d.line is not None]
        missing, extra = match_diagnostics(scenario.annotations, located)
        extra += self.claim_unlocated(
            result, scenario, [d for d in warnings if d.line is None])
        self.report_missing(result, missing, scenario.source_rel)
        self.check_forbidden(result, scenario, diagnostics)
        if extra:
            result.status = FAIL
            result.problems.append("warnings produced, but not annotated:\n" + indent(
                "\n".join(d.describe(self.by_number) for d in extra)))

        if scenario.diagnostics is not None and len(diagnostics) != scenario.diagnostics:
            result.status = FAIL
            result.problems.append(
                f"{len(diagnostics)} diagnostics, but cases.toml declares "
                f"diagnostics = {scenario.diagnostics}")

    def check_recovery(self, result: Result, scenario: Scenario,
                       diagnostics: list[Diagnostic]) -> None:
        """The recover row of the category table: exit exactly 1, the expected
        diagnostic count, no crash and no hang.

        The point of recover is that the compiler kept going and produced a sane
        count, so it does not require every diagnostic to be annotated — a
        scenario whose diagnostics are recovery artifacts would otherwise have to
        pin positions that recovery is free to move. The other two assertions are
        already made elsewhere and are not repeated here: a crash is an exit
        status outside the taxonomy, which check_exit catches exactly (R1.2), and
        a hang is the wall-clock timeout in execute (R1.3).
        """
        if len(diagnostics) != scenario.diagnostics:
            result.status = FAIL
            result.problems.append(
                f"{len(diagnostics)} diagnostics, but cases.toml declares "
                f"diagnostics = {scenario.diagnostics}\n"
                + indent("\n".join(d.describe(self.by_number) for d in diagnostics)))

    def run_driver(self, scenario: Scenario, spec: RunSpec,
                   out_dir: Path, started: float) -> Result:
        """The driver row of the category table: invoke conec without valid Cone
        source and assert the exact exit code.

        argv is the whole invocation. Nothing is appended — no -o, no source —
        because what is under test is what conec does with the command line it
        was given, and an argument the runner added would be part of the answer.
        """
        result = Result(scenario, spec, PASS, 0.0)
        cmd = [str(self.conec), *scenario.argv]
        result.commands.append(quote(cmd))

        # --check writes nothing: the folder -o names holds the same files, each
        # as it was, after the run
        def folder_state() -> dict[str, tuple[int, int]] | None:
            if "--check" not in scenario.argv or "-o" not in scenario.argv:
                return None
            folder = REPO / scenario.argv[scenario.argv.index("-o") + 1]
            return {p.name: (p.stat().st_size, p.stat().st_mtime_ns)
                    for p in folder.iterdir() if p.is_file()}

        before = folder_state()
        invoked = execute(cmd, REPO, out_dir, "conec",
                          self.compile_timeout_for(scenario, spec), self.args.max_output)
        result.compiled = invoked
        if invoked.killed:
            result.status = FAIL
            result.problems.append(f"compiler {invoked.killed}")
        else:
            self.check_exit(result, scenario, invoked)
            if before is not None and folder_state() != before:
                result.status = FAIL
                result.problems.append("--check wrote to its output folder")
            # coneOptSet reports bad options and prints usage on stdout, not
            # stderr, so a driver failure is invisible without this. Usage runs
            # to sixty lines and says nothing about why the case failed, so only
            # the head of it is shown.
            if result.status == FAIL and invoked.stdout.strip():
                result.problems.append("stdout:\n" + indent(head(invoked.stdout, 10)))
        result.seconds = time.monotonic() - started
        return result

    def link_and_run(self, result: Result, scenario: Scenario,
                     spec: RunSpec, out_dir: Path) -> None:
        """R3.7. Compiles, links against conestd, executes, compares stdout."""
        reason = self.linker.prepare()
        if reason:
            result.status = SKIP
            result.note = f"not linked: {reason}"
            result.no_link = reason
            return
        stem = scenario.source.stem
        obj = out_dir / f"{stem}.{object_extension(spec.options)}"
        exe = out_dir / (f"{stem}.exe" if IS_WINDOWS else stem)
        ext = object_extension(spec.options)
        objs = [obj, *(out_dir / f"{lib.stem}.{ext}" for lib in scenario.link)]
        bitcode = [o.with_suffix(".bc") for o in objs if o.with_suffix(".bc").exists()]
        if self.lto_for(scenario, spec) and bitcode:
            # The compiles wrote bitcode; one ThinLTO link makes their objects
            # (a C source linked, or a debug build, is an object already)
            lto_dir = out_dir / "lto"
            lto_dir.mkdir(exist_ok=True)
            lto_cmd = [str(self.conec), "--lto-link", "-o", str(lto_dir), *map(str, bitcode)]
            result.commands.append(quote(lto_cmd))
            made = execute(lto_cmd, REPO, out_dir, "lto-link",
                           self.compile_timeout_for(scenario, spec), self.args.max_output)
            if made.killed or made.code != 0:
                result.status = FAIL
                result.problems.append(
                    "the ThinLTO link " + (f"was {made.killed}" if made.killed else f"exited {made.code}")
                    + "\n" + indent(made.stdout + made.stderr))
                return
            objs = [o for o in objs if not o.with_suffix(".bc").exists()] \
                + [lto_dir / f"{i}.{ext}" for i in range(len(bitcode))]
        link_cmd = self.linker.command(objs, exe)
        if scenario.linux_link == "gc":
            # Congo's own link line, so the pin follows what users get (the release
            # one passes --gc-sections), not a flag this harness adds
            link_cmd = congo_linker(self.linker.conestd).command(
                objs, exe, release="--debug" not in spec.options)
        result.commands.append(quote(link_cmd))
        linked = execute(link_cmd, REPO, out_dir, "link",
                         self.timeout_for(scenario), self.args.max_output, env=self.linker.env)
        if scenario.linux_link == "duplicate":
            text = linked.stdout + linked.stderr
            if linked.code == 0 or "multiple definition" not in text:
                result.status = FAIL
                result.problems.append(
                    f"the link of two objects defining one symbol should fail with 'multiple definition'; it exited {linked.code}\n"
                    + indent(text))
            return
        if linked.code != 0:
            result.status = FAIL
            result.problems.append(
                f"link failed with status {linked.code}\n"
                + indent(linked.stdout + linked.stderr))
            return

        if scenario.linux_link == "gc":
            listed = run_limited(["nm", str(exe)], SHORT, capture_output=True, text=True, errors="replace").stdout
            kept = re.search(r"\sprintFloat$", listed, re.M) is not None
            wanted = "--debug" in spec.options
            if kept != wanted:
                result.status = FAIL
                result.problems.append(
                    "printFloat, which the program never calls, "
                    + ("was removed by a debug link, which must keep it" if wanted
                       else "is still in the program after a release link (--gc-sections), which must drop it"))

        result.commands.append(quote([str(exe)]))
        ran = execute([str(exe)], REPO, out_dir, "program",
                      self.timeout_for(scenario), self.args.max_output, env=self.linker.env,
                      debuggee=True)
        if ran.killed:
            result.status = FAIL
            result.problems.append(f"program {ran.killed}")
            # What it wrote to stderr says how far it got: a panic's line, say,
            # before an end that never came
            if ran.stderr.strip():
                result.problems.append("stderr:\n" + indent(head(ran.stderr, 10)))
            return
        if ran.code != scenario.program_exit:
            result.status = FAIL
            result.problems.append(f"program exited {ran.code}, expected {scenario.program_exit}"
                                   + dll_note(ran.code, exe))
            return

        # Recorded here, before the comparison rather than after it, because a
        # mismatch is exactly the case bless exists for: what the program
        # printed is the candidate expectation whether or not it matched.
        result.program_stdout = ran.stdout

        expected_path = expectation_file(scenario.source, ".out")
        if not expected_path.exists():
            result.status = FAIL
            result.problems.append(f"no expected stdout at {expected_path.name}")
            return
        expected = normalize(expected_path.read_text(encoding="utf-8"))
        if trimmed(ran.stdout) != trimmed(expected):
            result.status = FAIL
            result.problems.append("stdout does not match "
                                   + expected_path.name + ":\n" + indent(delta(
                                       trimmed(expected), trimmed(ran.stdout),
                                       expected_path.name, "actual")))

        # A program that writes to stderr on purpose -- a panic's report --
        # pins it in a .err file beside the .out, compared the same way. Without
        # one, stderr is not compared. Written by hand: bless leaves it alone.
        err_path = expectation_file(scenario.source, ".err")
        if err_path.exists():
            expected_err = normalize(err_path.read_text(encoding="utf-8"))
            actual_err = normalize(ran.stderr)
            for mask in scenario.stderr_mask:
                actual_err = re.sub(mask, "<masked>", actual_err)
            src_dir = scenario.source.parent
            expected_err = without_foreign_lines(expected_err, src_dir)
            actual_err = without_foreign_lines(actual_err, src_dir)
            if trimmed(actual_err) != trimmed(expected_err):
                result.status = FAIL
                result.problems.append("stderr does not match "
                                       + err_path.name + ":\n" + indent(delta(
                                           trimmed(expected_err), trimmed(actual_err),
                                           err_path.name, "actual")))

    def check_artifacts(self, result: Result, scenario: Scenario,
                        out_dir: Path, target: str,
                        options: tuple[str, ...] | None = None) -> None:
        """R2.3. Named checks against a generated artifact — LLVM IR, the
        symbols it declares, the target's assembly, or a run's stdout — for
        what has no source line to attach to."""
        symbols: dict[str, str] = {}
        for check in scenario.checks:
            if check.target != target:
                continue
            if check.hosts and HOST_OS not in check.hosts:
                continue
            # The scenario's own object, or a linked package's
            stem = check.object or scenario.source.stem
            if check.target in ("llvmir", "preir"):
                # genllvm writes <srcname>.ir after optimization and .preir
                # before it. The post-optimization dump is what reaches the
                # object file, so 'llvmir' is for what must survive the
                # optimizer -- which, since a program's definitions are all
                # internal, is only what 'main' reaches. 'preir' is for what
                # generation wrote: the optimizer deletes an internal
                # definition nothing references and folds the rest into
                # 'main', so an instruction, a type or a signature in a
                # 'compile' scenario, or in a function 'main' absorbs, is
                # read before it runs.
                suffix = ".ir" if check.target == "llvmir" else ".preir"
                artifact = out_dir / f"{stem}{suffix}"
                if not artifact.exists():
                    result.status = FAIL
                    result.problems.append(
                        f"check {check.name!r}: no LLVM IR dump at {artifact.name}")
                    continue
                text = normalize(artifact.read_text(encoding="utf-8", errors="replace"))
            elif check.target == "symbols":
                # A symbol's spelling and linkage are generation's facts, so
                # they are read where generation wrote them: the optimizer
                # drops an internal definition nothing references, and a
                # check on an uncalled definition must still see it. The
                # derived lines are written beside the dump for reading.
                artifact = out_dir / f"{stem}.preir"
                if not artifact.exists():
                    result.status = FAIL
                    result.problems.append(
                        f"check {check.name!r}: no LLVM IR dump at {artifact.name}")
                    continue
                if stem not in symbols:
                    ir = normalize(artifact.read_text(encoding="utf-8", errors="replace"))
                    symbols[stem] = "\n".join(symbol_lines(ir)) + "\n"
                    (out_dir / f"{stem}.symbols").write_text(
                        symbols[stem], encoding="utf-8")
                text = symbols[stem]
            elif check.target == "file":
                # A produced artifact's name: the file must exist in the output
                # folder, and 'contains' / 'excludes' read what it holds
                artifact = out_dir / check.file
                if not artifact.is_file():
                    result.status = FAIL
                    result.problems.append(
                        f"check {check.name!r}: the compile wrote no file {check.file!r}")
                    continue
                text = normalize(artifact.read_text(encoding="utf-8", errors="replace"))
            elif check.target == "trust":
                text = normalize((out_dir / f"{stem}.trust").read_text(encoding="utf-8", errors="replace"))
            elif check.target == "layout":
                text = normalize((out_dir / f"{stem}.layout").read_text(encoding="utf-8", errors="replace"))
            elif check.target == "spans":
                text = normalize((out_dir / f"{stem}.spans").read_text(encoding="utf-8", errors="replace"))
            elif check.target == "docs":
                text = normalize((out_dir / f"{stem}.docs").read_text(encoding="utf-8", errors="replace"))
            elif check.target == "meta":
                # What --meta-ir wrote: each '#each' with the IR of the passes the parser made of it
                artifact = out_dir / f"{stem}.meta"
                if not artifact.exists():
                    result.status = FAIL
                    result.problems.append(
                        f"check {check.name!r}: no '#each' dump at {artifact.name}")
                    continue
                text = normalize(artifact.read_text(encoding="utf-8", errors="replace"))
            elif check.target == "asm":
                # What --asm wrote: the target's own assembly, named as its
                # tools name it (genlOut)
                found = [out_dir / f"{stem}.{ext}" for ext in ("spvasm", "wat", "asm", "s")
                         if (out_dir / f"{stem}.{ext}").exists()]
                if not found:
                    result.status = FAIL
                    result.problems.append(
                        f"check {check.name!r}: no assembly for {stem}")
                    continue
                text = normalize(found[0].read_text(encoding="utf-8", errors="replace"))
            else:
                text = result.program_stdout or ""
            if check.within is not None:
                text = within_lines(text, check.within)
            for needle in check.contains:
                needle = host_needle(needle, check.target, options)
                if needle is None:
                    continue
                if needle not in text + "\n":
                    result.status = FAIL
                    result.problems.append(
                        f"check {check.name!r} ({check.target}): expected to contain "
                        f"{needle!r}")
            for needle in check.excludes:
                if needle in text:
                    result.status = FAIL
                    result.problems.append(
                        f"check {check.name!r} ({check.target}): expected not to contain "
                        f"{needle!r}")
            for pattern, count in check.matches:
                found = count_matching_lines(text, pattern)
                if found != count:
                    result.status = FAIL
                    result.problems.append(
                        f"check {check.name!r} ({check.target}): expected {count} line(s) "
                        f"matching {pattern!r}, found {found}")


def within_lines(text: str, marker: str) -> str:
    """The lines of 'text' holding 'marker'; for a 'define' line, through the
    closing '}' of that function."""
    out: list[str] = []
    body = False
    for line in text.split("\n"):
        if body:
            out.append(line)
            body = line != "}"
        elif marker in line:
            out.append(line)
            body = line.startswith("define") and line.rstrip().endswith("{")
    return "\n".join(out)


def trimmed(text: str) -> list[str]:
    lines = text.split("\n")
    while lines and not lines[-1].strip():
        lines.pop()
    return lines


def head(text: str, limit: int) -> str:
    lines = trimmed(text)
    if len(lines) <= limit:
        return "\n".join(lines)
    return "\n".join(lines[:limit] + [f"... {len(lines) - limit} more lines"])


def indent(text: str, prefix: str = "    ") -> str:
    return "\n".join(prefix + line for line in text.rstrip().split("\n"))


def delta(expected: list[str], actual: list[str], left: str, right: str) -> str:
    return "\n".join(difflib.unified_diff(
        expected, actual, fromfile=left, tofile=right, lineterm="", n=2))


# ---------------------------------------------------------------------------
# Bless (R4.2, R4.4)
# ---------------------------------------------------------------------------
#
# Bless records what the compiler actually produced as the new expectation. It
# rewrites two things and nothing else: the tail of a //~ annotation -- the
# column after ':' and the quoted substring -- and the .out file of a 'run'
# scenario. It never adds an annotation, never deletes one, and never touches
# cases.toml, because each of those is an authoring decision. A diagnostic no
# annotation claims is reported so that the author can write its code name
# (R2.9); an annotation nothing produced is reported so that the author can
# decide whether the diagnostic should have been produced or the annotation
# should go.
#
# Bless checks nothing. The review of its diff is the safety mechanism, which is
# why it refuses anything that says the change was behavioral rather than
# cosmetic: a changed exit status, or a crash.

LINE_SPLIT_RE = re.compile(r"(\r\n|\n)")


def split_lines(raw: str) -> tuple[list[str], list[str]]:
    """Split text into line bodies and the terminator each line carries.

    R4.1: bless preserves whatever line endings the file already uses rather
    than converting it, and a file may hold both. Keeping each terminator beside
    its own line means an untouched line is written back byte for byte and a
    rewritten one keeps the ending it had. ``parse_annotations`` breaks lines at
    the same two sequences, so the line numbers on both sides agree.
    """
    parts = LINE_SPLIT_RE.split(raw)
    return parts[0::2], parts[1::2] + [""]


def dominant_ending(raw: bytes) -> str:
    """The line ending a file mostly uses, for one being rewritten whole."""
    crlf = raw.count(b"\r\n")
    return "\r\n" if crlf > raw.count(b"\n") - crlf else "\n"


def escape_annotation_message(text: str) -> str:
    """Quote a diagnostic message for the annotation grammar, which reads the
    two escapes ``parse_annotations`` unescapes and no others."""
    return text.replace("\\", "\\\\").replace('"', '\\"')


def sole_placement(expected: list[Annotation], produced: list[Diagnostic]
                   ) -> list[tuple[Annotation, Diagnostic]] | None:
    """The one way to give every annotation its own compatible diagnostic.

    Reached only where a code and a line are shared, so the quoted substring is
    all that is left to separate them. Returns None where there is no such
    assignment or more than one: R4.4 says a scenario whose annotations bless
    cannot place unambiguously is reported, not guessed at, and the orders the
    two sides happen to arrive in are exactly the kind of guess it rules out.
    """
    found: list[list[tuple[Annotation, Diagnostic]]] = []

    def walk(index: int, taken: frozenset[int],
             chosen: list[tuple[Annotation, Diagnostic]]) -> None:
        if len(found) > 1:
            return
        if index == len(expected):
            found.append(list(chosen))
            return
        annotation = expected[index]
        for position, candidate in enumerate(produced):
            if position in taken:
                continue
            if annotation.message is not None \
                    and annotation.message not in candidate.message:
                continue
            chosen.append((annotation, candidate))
            walk(index + 1, taken | {position}, chosen)
            chosen.pop()

    walk(0, frozenset(), [])
    return found[0] if len(found) == 1 else None


def place_annotations(expected: list[Annotation], produced: list[Diagnostic],
                      files: dict[str, int]):
    """Pair annotations with diagnostics loosely enough to bless (R4.4).

    ``match_diagnostics`` keys on code, line and column, which is precisely what
    bless cannot do: the column is the thing that may be wrong, so it cannot
    also be part of the key. Bless pairs on code and line alone, and where one
    line carries two annotations for one code it falls back on the quoted
    substring, which is then the only discriminator left --
    ``lexical_reject_tokens`` is the case that needs it, with two diagnostics
    sharing a code, a line *and* a column.

    Returns the pairs, the annotations nothing produced, the diagnostics no
    annotation claims, and the (code, line) groups that stayed ambiguous. The
    first two are reported rather than acted on, since writing or deleting an
    annotation is the author's decision; the third refuses the scenario.

    ``files`` maps every file the scenario's annotations may live in to that
    file's length, and grouping keys on the path as well as the code and line,
    so an annotation in a support module is never placed against a diagnostic
    from the scenario's own source.
    """
    groups: dict[tuple[str, int, int], tuple[list[Annotation], list[Diagnostic]]] = {}
    for annotation in expected:
        groups.setdefault((annotation.path, annotation.code, annotation.line),
                          ([], []))[0].append(annotation)
    for diagnostic in produced:
        path = normalize_path(diagnostic.path or "")
        if path not in files:
            continue
        # A diagnostic at the EOF token is reported on the line after the last
        # when the file ends with a newline, and on the last line when it does
        # not. match_diagnostics accepts either against an annotation on the
        # final line, so bless has to group them the same way or it would refuse
        # to write a column it can see perfectly well.
        line = diagnostic.line
        if files[path] and line == files[path] + 1:
            line = files[path]
        groups.setdefault((path, diagnostic.code, line), ([], []))[1].append(diagnostic)

    pairs: list[tuple[Annotation, Diagnostic]] = []
    unproduced: list[Annotation] = []
    unclaimed: list[Diagnostic] = []
    ambiguous: list[tuple[list[Annotation], list[Diagnostic]]] = []
    for key in sorted(groups):
        annotations, diagnostics = groups[key]
        if len(annotations) == 1 and len(diagnostics) == 1:
            pairs.append((annotations[0], diagnostics[0]))
        elif not diagnostics:
            unproduced += annotations
        elif not annotations:
            unclaimed += diagnostics
        else:
            placed = sole_placement(annotations, diagnostics)
            if placed is None:
                ambiguous.append((annotations, diagnostics))
            else:
                pairs += placed
                claimed = {id(d) for _, d in placed}
                unclaimed += [d for d in diagnostics if id(d) not in claimed]
    return pairs, unproduced, unclaimed, ambiguous


def rewrite_annotation(line: str, annotation: Annotation,
                       produced: Diagnostic) -> str | None:
    """Rewrite one ``//~``'s column and quoted substring, and nothing else.

    R4.4 makes this a line-oriented edit rather than a parse-and-reserialize, so
    the two fields are replaced by their spans within the line the author wrote.
    The indentation, the position of the ``//~``, the caret run, the code name,
    the ``follow-on`` flag, the spacing between fields and any trailing
    whitespace all survive byte for byte, whether or not this runner would have
    written them that way.

    A field is rewritten only where what it asserts no longer holds, so a
    correct expectation is left alone and the diff stays the size of the change
    (R4.2). That matters for the substring in particular: the guidance is to pin
    the fragment that identifies a diagnostic rather than the whole sentence, so
    a fragment that still identifies it is still right and there is nothing to
    bless. Where one has to be written, the whole message goes in, since bless
    has no way to know which fragment of a new message the author would choose.

    A field the author left off stays off. Adding a column to an annotation
    written without one would tighten an expectation that was deliberately
    loose, which is the same overreach as adding an annotation outright.
    Returns None where the line already says the right thing.
    """
    at = line.find("//~")
    marker = ANNOT_RE.match(line[at:])
    parsed = ANNOT_BODY_RE.match(marker.group(2))
    base = at + marker.start(2)

    edits: list[tuple[int, int, str]] = []
    if annotation.col is not None and produced.col is not None \
            and annotation.col != produced.col:
        start, end = parsed.span("col")
        edits.append((base + start, base + end, str(produced.col)))
    if annotation.message is not None \
            and annotation.message not in produced.message:
        start, end = parsed.span("message")
        edits.append((base + start, base + end,
                      escape_annotation_message(produced.message)))
    if not edits:
        return None
    for start, end, text in sorted(edits, reverse=True):
        line = line[:start] + text + line[end:]
    return line


def plan_source_edits(pairs: list[tuple[Annotation, Diagnostic]]
                      ) -> tuple[dict[str, dict[int, str]], list[str]]:
    """The new text of every annotation line that needs one.

    Keyed by the repo-relative path of the file the annotation lives in and
    then by line, because a scenario's annotations may be spread across its own
    source and the support modules it pulls in.
    """
    edits: dict[str, dict[int, str]] = {}
    described: list[str] = []
    cached: dict[str, list[str]] = {}
    for annotation, produced in pairs:
        if annotation.path not in cached:
            cached[annotation.path] = split_lines(
                (REPO / annotation.path).read_bytes().decode("utf-8"))[0]
        bodies = cached[annotation.path]
        index = annotation.annot_line - 1
        rewritten = rewrite_annotation(bodies[index], annotation, produced)
        if rewritten is None:
            continue
        edits.setdefault(annotation.path, {})[annotation.annot_line] = rewritten
        described.append(f"{Path(annotation.path).name}:{annotation.annot_line}:"
                         f"\n  - {bodies[index].strip()}"
                         f"\n  + {rewritten.strip()}")
    return edits, described


def apply_source_edits(source: Path, edits: dict[int, str]) -> None:
    """Write the rewritten lines back, leaving every other byte as it was."""
    raw = source.read_bytes().decode("utf-8")
    bodies, endings = split_lines(raw)
    for number, text in edits.items():
        bodies[number - 1] = text
    source.write_bytes("".join(
        body + ending for body, ending in zip(bodies, endings)).encode("utf-8"))


def plan_expected_stdout(path: Path, stdout: str) -> tuple[bytes, str] | None:
    """The new bytes of a ``run`` scenario's .out file, or None if unchanged.

    The comparison ignores trailing blank lines and line endings (R4.1), so what
    is written is the program's output canonicalized the same way: its lines,
    each terminated with the ending the file already used. A file being rewritten
    whole has no per-line ending to preserve, so it keeps its dominant one.
    """
    ending = dominant_ending(path.read_bytes()) if path.exists() else "\n"
    wanted = "".join(line + ending for line in trimmed(stdout)).encode("utf-8")
    if path.exists() and path.read_bytes() == wanted:
        return None
    return wanted, f"{path.name}: {len(trimmed(stdout))} lines of stdout"


@dataclass
class Blessing:
    """What bless did, or would not do, for one scenario."""
    scenario: Scenario
    refusal: str = ""
    # An xfail scenario is passed over every time, by design. That is routine
    # rather than a fault, so it is not counted as a refusal in the exit status —
    # otherwise bless could never exit 0 on a corpus that records any defect at
    # all, and the exit status would stop meaning anything.
    routine: bool = False
    rewrote: list[str] = field(default_factory=list)
    reported: list[str] = field(default_factory=list)

    @property
    def mark(self) -> str:
        if self.refusal:
            return "REFUSED"
        return "blessed" if self.rewrote else "-"


def annotated_diagnostics(scenario: Scenario, result: Result) -> list[Diagnostic]:
    """The located diagnostics this scenario's category expects annotated.

    The same split ``check_rejection`` and ``check_warning`` make: a warn
    scenario annotates its warnings, and an error it also produced is a failure
    of that scenario rather than something to place against an annotation.
    """
    located = [d for d in result.diagnostics if d.line is not None]
    if scenario.category == "warn":
        located = [d for d in located if d.is_warning]
    return located


def bless_scenario(scenario: Scenario, results: list[Result],
                   by_number: dict[int, str]) -> Blessing:
    """Record what one scenario produced, or refuse and say why."""
    blessing = Blessing(scenario)

    # R3.8. An xfail scenario's expectations describe the defect the mark
    # exists to record. Blessing them to the buggy output would make the case
    # pass, which the suite then reports as an XPASS, and would erase the
    # description in the same stroke.
    if scenario.xfail:
        blessing.refusal = (
            "marked xfail: its expectations record a defect rather than claim to"
            " be current, so what the compiler produces is not a new one")
        blessing.routine = True
        return blessing

    # A package's generated include file is recorded as its golden file. The
    # program was not compiled against a stale one, so what else it produced
    # is recorded by the next bless
    goldens = {path: text for result in results for path, text in result.generated.items()}
    if goldens:
        for path, text in goldens.items():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(text.encode("utf-8"))
        blessing.rewrote = [f"{path.name}: the include file its package generated" for path in goldens]
        return blessing

    for result in results:
        where = "" if result.run.name == "default" else f"run {result.run.name}: "
        produced = result.compiled
        if produced is None or produced.killed:
            blessing.refusal = (
                f"{where}compiler {produced.killed if produced else 'never ran'}."
                f" Nothing that hangs or floods has an expectation to record")
            return blessing
        # An exit status outside the taxonomy is a crash, and a status inside it
        # that is not the one the category or cases.toml asked for is a
        # behavioral change. Neither is a stale expectation, so neither is
        # something bless may absorb (R4.2).
        if produced.code not in EXIT_NAMES:
            blessing.refusal = (
                f"{where}exit status {produced.code} is not in the ErrorCode"
                f" taxonomy, so the compiler crashed rather than finished")
            return blessing
        if produced.code != scenario.exit_code:
            blessing.refusal = (
                f"{where}exit status {produced.code} ({EXIT_NAMES[produced.code]}),"
                f" where the scenario expects {scenario.exit_code}"
                f" ({EXIT_NAMES.get(scenario.exit_code, '?')}). Something"
                f" behavioral changed, which is not a thing to bless")
            return blessing

    # Every run of a scenario shares one source and one .out file, so two runs
    # that disagree about what belongs in them have no single answer to write.
    # No scenario declares more than one run today; this keeps the day one does
    # from silently getting whichever run finished last.
    agreed: tuple[dict[str, dict[int, str]], bytes | None] | None = None
    described: list[str] = []
    reported: list[str] = []

    # Every file the scenario's annotations may live in, and how long each is,
    # so an EOF diagnostic groups against the final line of its own file.
    annot_files = {file.relative_to(REPO).as_posix():
                   count_lines(file.read_text(encoding="utf-8", errors="replace"))
                   for file in scenario.annot_sources}

    for result in results:
        edits: dict[str, dict[int, str]] = {}
        if scenario.category in ANNOTATABLE:
            pairs, unproduced, unclaimed, ambiguous = place_annotations(
                scenario.annotations, annotated_diagnostics(scenario, result),
                annot_files)
            if ambiguous:
                blessing.refusal = "\n".join(
                    [f"{len(ambiguous)} annotation group(s) bless cannot place"
                     f" unambiguously, so nothing in this scenario was written"
                     f" (R4.4). Distinguish them by their quoted substrings:"]
                    + [indent(f"line {a[0].line}, {a[0].code_name}:\n"
                              + indent("\n".join(
                                  [f"annotation {x.describe()}" for x in a]
                                  + [f"produced   {d.describe(by_number)}" for d in p])))
                       for a, p in ambiguous])
                return blessing
            edits, lines = plan_source_edits(pairs)
            described += lines
            # Never written, only reported: bless does not know the code name of
            # a diagnostic that appeared, and an annotation nothing produced may
            # be a regression rather than a stale expectation (R4.4).
            reported += [f"produced, and no annotation claims it: "
                         f"{d.describe(by_number)}" for d in unclaimed]
            reported += [f"annotated, and not produced: {a.describe_in(scenario.source_rel)}"
                         for a in unproduced]

        stdout: bytes | None = None
        if scenario.category == "run":
            expected_path = expectation_file(scenario.source, ".out")
            if result.program_stdout is None:
                reported.append(
                    f"{expected_path.name} left alone: the program did not run to"
                    f" completion, so it printed no expectation to record"
                    + (f" ({result.note})" if result.note else ""))
            else:
                planned = plan_expected_stdout(expected_path, result.program_stdout)
                if planned is not None:
                    stdout, summary = planned
                    described.append(summary)

        if agreed is None:
            agreed = (edits, stdout)
        elif agreed != (edits, stdout):
            blessing.refusal = (
                f"run {result.run.name} would record something different from"
                f" run {results[0].run.name}, and they share one source file")
            return blessing

    if agreed is not None:
        edits, stdout = agreed
        for rel, lines in edits.items():
            apply_source_edits(REPO / rel, lines)
        if stdout is not None:
            expectation_file(scenario.source, ".out").write_bytes(stdout)
    blessing.rewrote = described
    blessing.reported = reported
    return blessing


def bless(results: list[Result], scenarios: list[Scenario],
          by_number: dict[int, str]) -> int:
    """R4.2. Re-record the selected scenarios, in tier order like a run.

    Refusal is per scenario, not per suite: one case whose behavior changed does
    not stop the others from being recorded, so a wide rewrite is not held up by
    the one file that needs a person to look at it.
    """
    by_scenario: dict[str, list[Result]] = {}
    for result in results:
        by_scenario.setdefault(result.scenario.name, []).append(result)

    blessings = []
    for scenario in sorted(scenarios, key=lambda s: s.sort_key):
        chosen = sorted(by_scenario.get(scenario.name, []), key=lambda r: r.run.name)
        if not chosen:
            continue
        # A fault in bless itself refuses its own scenario rather than the whole
        # run, the same way a fault in the runner fails only its own case. The
        # planning that reads and decodes a source runs before anything is
        # written, so the usual failure leaves the scenario untouched.
        try:
            blessings.append(bless_scenario(scenario, chosen, by_number))
        except Exception as broken:                        # noqa: BLE001
            blessings.append(Blessing(
                scenario, refusal=f"bless itself failed: {broken!r}"))

    tier = group = None
    for blessing in blessings:
        if blessing.scenario.tier != tier:
            tier = blessing.scenario.tier
            group = None
            print(f"\ntier {tier}")
        if blessing.scenario.group != group:
            group = blessing.scenario.group
            print(f"  {group}")
        detail = ""
        if blessing.rewrote:
            detail = f"{len(blessing.rewrote)} expectation(s) recorded"
        if blessing.reported:
            detail += f"{', ' if detail else ''}{len(blessing.reported)} reported"
        print(f"    {blessing.mark:<7}  {blessing.scenario.name:<28} {detail}")

    for blessing in blessings:
        if not ((blessing.refusal and not blessing.routine) or blessing.reported):
            continue
        print("\n" + "=" * 72)
        print(f"{blessing.scenario.name}  ({blessing.scenario.category})")
        if blessing.refusal:
            print(indent("refused: " + blessing.refusal, "  "))
        for note in blessing.reported:
            print(indent("not written, for you to decide: " + note, "  "))

    written = sum(len(b.rewrote) for b in blessings)
    refused = [b for b in blessings if b.refusal and not b.routine]
    passed_over = [b for b in blessings if b.routine]
    print("\n" + "=" * 72)
    summary = (f"{len(blessings)} scenarios: {written} expectation(s) recorded")
    if passed_over:
        summary += f", {len(passed_over)} xfail passed over"
    if refused:
        summary += f", {len(refused)} scenario(s) REFUSED"
    noted = sum(len(b.reported) for b in blessings)
    if noted:
        summary += f", {noted} reported and not written"
    print(summary)
    print("Bless checks nothing. Review the diff.")
    # Exit 0 means one thing: the corpus now describes what the compiler does.
    # A refusal (R4.2 — a changed exit status, a crash, annotations bless cannot
    # place) and a report (R4.4 — a diagnostic that appeared or vanished, which
    # only an author can write or delete) both leave that untrue, so both are
    # failures. Passing over an xfail leaves nothing untrue and does not count,
    # or bless could never exit 0 on a corpus recording any defect at all.
    return 1 if refused or noted else 0


# ---------------------------------------------------------------------------
# Reporting
# ---------------------------------------------------------------------------

def no_link_status(results: list[Result], allow: bool, status: int) -> int:
    """The run's exit status once the skips for want of a linker are counted.
    Such a run tested none of what it skipped, so it is not a success, unless
    ``--allow-no-link`` says this machine is meant to have no linker."""
    skipped = [r for r in results if r.no_link]
    if not skipped or allow:
        return status
    print(f"error: {len(skipped)} run scenarios skipped for want of a linker:"
          f" {skipped[0].no_link} (--allow-no-link accepts this)")
    return status or 1


MARK = {PASS: "pass", FAIL: "FAIL", SKIP: "skip", XFAIL: "xfail", XPASS: "XPASS"}


def expected_failure(result: Result) -> Result:
    """R3.8. Translate a result under an ``xfail`` mark.

    A failure becomes XFAIL and stops being a failure; a pass becomes XPASS and
    starts being one, which is the half of the requirement that makes the mark
    honest — a defect fixed elsewhere has to be noticed here rather than leaving
    a case asserting a bug that no longer exists. A skip stays a skip: nothing
    ran, so there is nothing to have expected.
    """
    if not result.scenario.xfail or result.status == SKIP:
        return result
    if result.status == FAIL:
        result.status = XFAIL
        first = result.problems[0].split("\n")[0] if result.problems else ""
        result.note = f"expected failure: {first}" if first else "expected failure"
        return result
    result.status = XPASS
    result.problems = [
        "marked xfail, but the case passed. If the defect it recorded is fixed,"
        " drop the xfail; the mark must never outlive what it describes (R3.8)."
    ]
    return result


def report(results: list[Result], scenarios: list[Scenario]) -> int:
    """R2.8. Tier order, tier 0 first."""
    results.sort(key=lambda r: (r.scenario.sort_key, r.run.name))
    tier = group = None
    for result in results:
        if result.scenario.tier != tier:
            tier = result.scenario.tier
            group = None
            print(f"\ntier {tier}")
        if result.scenario.group != group:
            group = result.scenario.group
            print(f"  {group}")
        note = f"  ({result.note})" if result.note else ""
        print(f"    {MARK[result.status]:<5}  {result.label:<28} "
              f"{result.scenario.category:<8} {result.seconds * 1000:5.0f}ms{note}")

    # An XPASS is a failure of the suite's own bookkeeping rather than of the
    # compiler, but it fails the run and is reported the same way (R3.8).
    failures = [r for r in results if r.status in (FAIL, XPASS)]
    if failures:
        print("\n" + "=" * 72)
        print("FAILURES")
        for result in failures:
            print("=" * 72)
            print(f"{result.label}  ({result.scenario.category})"
                  f"  {result.scenario.description}")
            if result.scenario.source_rel:
                print(f"  source: {result.scenario.source_rel}")
            for command in result.commands:           # R4.3: the exact command line
                print(f"  command: {command}")
            for problem in result.problems:
                print(indent(problem, "  "))
            print()

    tally = {status: sum(1 for r in results if r.status == status) for status in MARK}
    print("=" * 72)
    summary = (f"{len(scenarios)} scenarios, {len(results)} runs: "
               f"{tally[PASS]} passed")
    if tally[XFAIL]:
        summary += f", {tally[XFAIL]} expected failures"
    if tally[SKIP]:
        summary += f", {tally[SKIP]} skipped"
    if tally[FAIL]:
        summary += f", {tally[FAIL]} FAILED"
    if tally[XPASS]:
        summary += f", {tally[XPASS]} UNEXPECTEDLY PASSED"
    print(summary)
    return 1 if failures else 0


def list_cases(scenarios: list[Scenario]) -> None:
    """R2.6."""
    tier = group = None
    for scenario in scenarios:
        if scenario.tier != tier:
            tier = scenario.tier
            group = None
            print(f"\ntier {tier}")
        if scenario.group != group:
            group = scenario.group
            print(f"  {group}")
        detail = scenario.category
        if scenario.xfail:
            detail += " xfail"
        if scenario.tags:
            detail += "  tags: " + ",".join(scenario.tags)
        if scenario.category in ANNOTATABLE:
            detail += f"  diagnostics: {len(scenario.annotations)}"
        elif scenario.category == "recover":
            detail += f"  diagnostics: {scenario.diagnostics}"
        print(f"    {scenario.name:<28} {detail}")
        if scenario.category == "driver":
            print(f"      argv: {' '.join(scenario.argv) or '(none)'}"
                  f"  exit {scenario.exit_code}")
        for spec in scenario.runs:
            if spec.name != "default":
                print(f"      run {spec.name}: {' '.join(spec.options)}")
        for check in scenario.checks:
            print(f"      check {check.name} ({check.target})")
    print(f"\n{len(scenarios)} scenarios, "
          f"{sum(len(s.runs) for s in scenarios)} runs")


# ---------------------------------------------------------------------------
# ErrorCode coverage (R6.4)
# ---------------------------------------------------------------------------

# Excluded from the coverage denominator, each for its own reason.
#
# The Exit* codes are not diagnostics: they are process exit statuses, asserted
# by every scenario's category (R1.2) and provoked deliberately by the driver
# group. Counting them as uncovered diagnostics would ask for reject scenarios
# that cannot exist.
BLOCK_MARKERS = ("ErrorCode", "WarnCode", "Uncounted")
# R6.6: WarnIndent goes dead when the language becomes free-form only, and the
# whole corpus is written in braces so that it can. Deliberately not chased.
#
# ErrorBadTree accuses the compiler rather than the program. It is what
# --checktree reports when a phase leaves a node with no type or no body, so no
# source can provoke it and a scenario that could would be asserting that the
# compiler is broken. It is covered the other way round: --checktree runs on
# every compile in the corpus, so every scenario asserts that it stays silent.
RETIRED_CODES = ("WarnIndent", "ErrorBadTree")


def diagnostic_codes(codes: dict[str, int]) -> dict[str, int]:
    """The Error*/Warn* codes a reject or warn scenario could name."""
    return {
        name: value for name, value in codes.items()
        if (name.startswith("Error") or name.startswith("Warn"))
        and name not in BLOCK_MARKERS and name not in RETIRED_CODES
    }


def unraised_codes(codes: dict[str, int]) -> set[str]:
    """Codes declared in error.h that nothing in the compiler ever raises.

    Building the group corpus turned up eleven of them, each found by whichever
    group would have owned it. Reporting them as merely "uncovered" is
    misleading: no scenario can ever cover a code with no call site, so the
    backlog looked eleven items longer than it was.

    This is derived rather than listed, so it cannot go stale. A code that gains
    a call site stops being reported here and starts being reported as genuinely
    uncovered, which is exactly the transition someone adding a diagnostic wants
    to see (R6.7).
    """
    sources = []
    for path in (p for d in C_SOURCE_DIRS for p in (REPO / d).rglob("*.c")):
        sources.append(path.read_text(encoding="utf-8", errors="replace"))
    blob = "\n".join(sources)
    return {name for name in codes if not re.search(rf"\b{re.escape(name)}\b", blob)}


def coverage(scenarios: list[Scenario]) -> dict[str, list[str]]:
    """Which scenarios name each code, by //~ annotation or unlocated entry."""
    named: dict[str, list[str]] = {}
    for scenario in scenarios:
        for annotation in scenario.annotations:
            named.setdefault(annotation.code_name, []).append(scenario.name)
        for entry in scenario.unlocated:
            code = entry.get("code")
            if code:
                named.setdefault(code, []).append(scenario.name)
    return {name: sorted(set(where)) for name, where in named.items()}


def coverage_report(scenarios: list[Scenario], codes: dict[str, int]) -> None:
    """R6.4. Which ErrorCode values have no case provoking them.

    The enum is a closed list, which is what makes this cheap and honest: the
    denominator is every diagnostic code the compiler can emit, not a guess. The
    uncovered list is the actionable half — it is what decides which scenario
    gets written next — so it is printed in full, in declaration order, with the
    number beside the name so a code can be found in error.h without a search.
    """
    interesting = diagnostic_codes(codes)
    named = coverage(scenarios)
    unraised = unraised_codes(codes)
    covered = {n: named[n] for n in interesting if n in named}
    uncovered = [n for n in interesting if n not in named and n not in unraised]
    unreachable = [n for n in interesting if n not in named and n in unraised]

    # A name in a scenario that is not a diagnostic code at all cannot happen:
    # parse_annotations rejects it. An excluded one can, and is worth saying.
    excluded_but_named = sorted(
        n for n in named if n in codes and n not in interesting)

    print("ErrorCode coverage (R6.4)")
    print(f"  from {ERROR_H.relative_to(REPO).as_posix()}, over all "
          f"{len(scenarios)} scenarios")
    print(f"  {len(covered)} of {len(interesting)} diagnostic codes covered, "
          f"{len(uncovered)} not, {len(unreachable)} raised by nothing")

    for kind, prefix in (("errors", "Error"), ("warnings", "Warn")):
        missing = [n for n in uncovered if n.startswith(prefix)]
        if not missing:
            continue
        print(f"\nuncovered {kind} ({len(missing)}) -- a scenario could provoke these")
        for name in missing:
            print(f"    {name:<24} {interesting[name]}")

    if unreachable:
        print(f"\nraised by nothing ({len(unreachable)}) -- declared in "
              f"{ERROR_H.name}, no call site in src/")
        print("    No scenario can cover these. Either the check each belongs to")
        print("    is unwritten, or the code should be deleted from the enum.")
        for name in unreachable:
            print(f"    {name:<24} {interesting[name]}")

    if covered:
        print(f"\ncovered ({len(covered)})")
        for name, where in covered.items():
            print(f"    {name:<24} {interesting[name]:<6} {', '.join(where)}")

    exits = sum(1 for n in codes if n.startswith("Exit"))
    print("\nexcluded from the denominator")
    for label, why in (
        (f"Exit* ({exits})", "process exit statuses, not diagnostics;"
                             " the driver group asserts them"),
        (", ".join(BLOCK_MARKERS), "block markers, never emitted"),
        ("WarnIndent", "dead once the language is free-form only (R6.6)"),
        ("ErrorBadTree", "a compiler defect no source can provoke;"
                         " --checktree asserts its silence everywhere"),
    ):
        print(f"    {label:<32}{why}")
    if excluded_but_named:
        print(f"    named anyway by a scenario: {', '.join(excluded_but_named)}")


# ---------------------------------------------------------------------------

def vcvars_cache_selftest() -> int:
    """The environment vcvars64.bat makes is run once and read from the cache file after:
    a stand-in vcvars64.bat counts its runs. Windows only (it is a batch file)."""
    import tempfile
    from unittest import mock

    if not IS_WINDOWS:
        return 0
    wrong: list[str] = []
    checks = 0

    def check(what: str, got, expected) -> None:
        nonlocal checks
        checks += 1
        if got != expected:
            wrong.append(f"  {what}: got {got!r}, expected {expected!r}")

    with tempfile.TemporaryDirectory(prefix="cone-vcvars-selftest-") as tmp:
        root = Path(tmp)
        runs = root / "runs.txt"
        fake = root / "vcvars64.bat"
        fake.write_text(f'@echo off\r\necho x>>"{runs}"\r\nset "PATH=C:\\fake-vs;%PATH%"\r\n'
                        'set "CONE_FAKE_VS=1"\r\n', encoding="utf-8")
        hung = root / "hung.bat"
        hung.write_text("@echo off\r\nping -n 60 127.0.0.1 >nul\r\n", encoding="utf-8")

        def count() -> int:
            return len(runs.read_text().split()) if runs.exists() else 0

        with mock.patch.dict(os.environ, {"LOCALAPPDATA": str(root / "local"), "PATH": "C:\\mine"}):
            os.environ.pop("CONE_VCVARS_NOCACHE", None)
            first = vcvars_environment(str(fake))
            check("first call", (VCVARS_SOURCE[0], count()), ("run", 1))
            check("first call's PATH", (first or {}).get("PATH", "").startswith("C:\\fake-vs;C:\\mine"), True)
            os.environ["PATH"] = "C:\\other"
            second = vcvars_environment(str(fake))
            check("second call", (VCVARS_SOURCE[0], count()), ("cache", 1))
            check("the caller's own PATH kept", (second or {}).get("PATH"), "C:\\fake-vs;C:\\other")
            check("a variable it sets", (second or {}).get("CONE_FAKE_VS"), "1")
            with mock.patch.dict(os.environ, {"CONE_VCVARS_NOCACHE": "1"}):
                vcvars_environment(str(fake))
            check("CONE_VCVARS_NOCACHE=1", (VCVARS_SOURCE[0], count()), ("run", 2))
            vcvars_cache_path().write_text("{ not json", encoding="utf-8")
            vcvars_environment(str(fake))
            check("a corrupt file", (VCVARS_SOURCE[0], count()), ("run", 3))
            vcvars_environment(str(fake))
            check("rebuilt, read again", (VCVARS_SOURCE[0], count()), ("cache", 3))
            os.utime(fake, (1_000_000_000, 1_000_000_000))
            vcvars_environment(str(fake))
            check("a changed modification time", (VCVARS_SOURCE[0], count()), ("run", 4))
            vcvars_cache_path().unlink()
            with mock.patch.dict(os.environ, {"CONGO_VCVARS_TIMEOUT": "2"}):
                started = time.monotonic()
                check("a hung run fails", vcvars_environment(str(hung)), None)
                check("and is stopped at the limit", time.monotonic() - started < 40, True)
            check("a failed run writes no file", vcvars_cache_path().exists(), False)
    if wrong:
        raise SuiteError("vcvars cache selftest failed:\n" + "\n".join(wrong))
    return checks


def linker_selftest() -> int:
    """The linker probe retries a timeout and nothing else, and a run that
    could not link does not exit 0. A Python script stands in for link.exe.
    Run by --selftest only: it has to wait out a time limit."""
    import contextlib
    import io
    import tempfile
    import types
    from unittest import mock

    wrong: list[str] = []
    checks = 0

    def check(what: str, got, expected) -> None:
        nonlocal checks
        checks += 1
        if got != expected:
            wrong.append(f"  {what}: got {got!r}, expected {expected!r}")

    with tempfile.TemporaryDirectory(prefix="cone-linker-selftest-") as tmp:
        def fake(name: str, body: str) -> list[str]:
            script = Path(tmp) / f"{name}.py"
            # Each start leaves one character behind, so they can be counted
            script.write_text(
                "import pathlib, time\n"
                f"log = pathlib.Path({str(Path(tmp) / name)!r})\n"
                "with log.open('a') as f: f.write('x')\n"
                "calls = len(log.read_text())\n" + body, encoding="utf-8")
            return [sys.executable, str(script)]

        def starts(name: str) -> int:
            return len((Path(tmp) / name).read_text())

        slow_once = fake("slow_once", "if calls == 1: time.sleep(60)\n"
                                      "print('Microsoft (R) Incremental Linker')\n")
        check("a timeout, then an answer", Linker._is_msvc_linker(slow_once, 10), True)
        check("starts of it", starts("slow_once"), 2)
        stuck = fake("stuck", "time.sleep(60)\n")
        check("two timeouts", Linker._is_msvc_linker(stuck, 1), None)
        other = fake("other", "print('link (GNU coreutils)')\n")
        probe = Linker._is_msvc_linker
        check("not Microsoft's", probe(other, 60), False)
        check("starts of it", starts("other"), 1)

        # Through prepare() and a run's skip to the exit status, as on Windows
        linker = Linker(Path(tmp))
        linker._vs_environment = lambda: {"PATH": ""}
        linker._is_msvc_linker = lambda tool, limit: probe(other, 60)
        result = Result(None, None, PASS, 0.0)
        with mock.patch.dict(globals(), IS_WINDOWS=True), \
                mock.patch("shutil.which", return_value="link.exe"):
            Runner.link_and_run(types.SimpleNamespace(linker=linker),
                                result, None, None, Path(tmp))
        reason = "no Microsoft link.exe in the Visual Studio environment"
        check("the skip", (result.status, result.no_link), (SKIP, reason))
        line = f"1 run scenarios skipped for want of a linker: {reason}"
        for allow, expected in ((False, 1), (True, 0)):
            said = io.StringIO()
            with contextlib.redirect_stdout(said):
                status = no_link_status([result], allow, 0)
            check(f"exit status, allow={allow}", status, expected)
            check(f"reason named, allow={allow}", line in said.getvalue(), not allow)

    if wrong:
        raise SuiteError("the linker probe is wrong:\n" + "\n".join(wrong))
    return checks


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(
        description="Run the Cone compiler test suite.",
        epilog="A selector is a group, a scenario, a check name, or tag:<phase>.")
    parser.add_argument("selectors", nargs="*",
                        help="what to run; everything, if omitted (R1.7)")
    parser.add_argument("--list", action="store_true",
                        help="print what would run, and run nothing (R2.6)")
    parser.add_argument("--since", nargs="?", const="", metavar="REV",
                        help=f"select from a diff: map the paths changed since"
                             f" REV through"
                             f" {TAGS_TOML.relative_to(REPO).as_posix()} and run"
                             f" what they name, reporting both (R2.5). REV may be"
                             f" a range (HEAD~1..HEAD); with no REV, the merge"
                             f" base with this branch's upstream, or HEAD where"
                             f" there is none")
    parser.add_argument("--coverage", action="store_true",
                        help="report ErrorCode values with no case, run nothing (R6.4)")
    parser.add_argument("--selftest", action="store_true",
                        help="check the symbol demangler against its worked examples,"
                             " which every run does first, and run nothing")
    parser.add_argument("--bless", action="store_true",
                        help="record what the compiler produced as the new"
                             " expectation, and review the diff (R4.2)")
    parser.add_argument("--bless-codes", action="store_true",
                        help=f"regenerate {CODES_TOML.relative_to(REPO).as_posix()}"
                             f" from error.h, and review the diff (R5.2)")
    parser.add_argument("--build", action="store_true",
                        help="build the compiler before running (R1.1)")
    parser.add_argument("--lto", action="store_true",
                        help="build each run scenario with ThinLTO (conec --lto, then"
                             " --lto-link): its compile writes bitcode, and the link"
                             " runs on the objects the ThinLTO link makes")
    parser.add_argument("--debug", action="store_true",
                        help="add --debug to every compile whose options do not already carry"
                             " it (--debug or -d), libraries a scenario builds included: the"
                             " whole suite as debug builds. Skips the optimised-IR and assembly"
                             " checks of the runs it changes, and the scenarios and runs marked"
                             " release_only")
    parser.add_argument("--allmethods", action="store_true",
                        help="add --allmethods to every compile: every method of every generic"
                             " type's instance is made, referred to or not, so what only an"
                             " unused method would refuse is refused")
    parser.add_argument("--diag-json-check", action="store_true",
                        help="compile every scenario's source a second time with --diag-format json"
                             " and check that every stderr line parses as JSON, that the records"
                             " count the diagnostics the text form printed, and that the exit"
                             " status is the same (row 1477)")
    parser.add_argument("--allow-stale", action="store_true",
                        help="warn instead of refusing when the binary predates a source")
    parser.add_argument("--allow-no-link", action="store_true",
                        help="exit 0 although run scenarios were skipped for want"
                             " of a linker (a machine with none on purpose)")
    parser.add_argument("--conec", type=Path, default=None,
                        help=f"compiler binary (default {default_conec().relative_to(REPO)})")
    parser.add_argument("--conestd", type=Path, default=None,
                        help="conestd library to link run scenarios against")
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 4,
                        help="cases to run at once (R1.5)")
    parser.add_argument("--timeout", type=float, default=None,
                        help=f"wall-clock seconds per process (R1.3; default"
                             f" {DEFAULT_TIMEOUT:g}). A scenario with its own"
                             f" 'timeout' key keeps the larger of the two")
    parser.add_argument("--compile-timeout", type=float, default=None,
                        help="wall-clock seconds per compiler process; acts as --timeout does"
                             " for a scenario with a 'compile_timeout' key (the larger of the"
                             " two wins); without it --timeout applies")
    parser.add_argument("--max-output", type=int, default=8 * 1024 * 1024,
                        help="bytes of output before a process is killed")
    args = parser.parse_args(argv)
    hard_errors_to_status()

    args.conec = (args.conec or default_conec()).resolve()
    if args.conestd is None:
        args.conestd = args.conec.parent / ("conestd.lib" if IS_WINDOWS else "libconestd.a")

    found: Selection | None = None
    try:
        # Before any case runs: a 'symbols' check asserts readings the
        # demangler produces, so a demangler that has drifted from the scheme
        # is reported here as one fault rather than as many failed checks.
        demangle_selftest()
        timeout_checks = timeout_selftest()
        linker_checks = msvc_path_selftest()
        forbid_checks = forbidden_selftest()
        matches_checks = matches_selftest()
        if args.selftest:
            print(f"note checker: {notecheck_selftest()} checks of its three rules hold")
            print(f"//~! forbidden text: {forbid_checks} checks hold")
            print(f"demangler: {len(DEMANGLE_EXAMPLES)} worked examples read as the scheme says")
            print(f"check 'matches': {matches_checks} checks of the count and its refusals hold")
            print(f"linker recognition: {linker_checks} checks hold")
            print(f"scenario timeout: {timeout_checks} checks of the key and the limit it chooses hold")
            print(f"vcvars cache: {vcvars_cache_selftest()} checks of its one run, reads, rebuilds and limit hold")
            print(f"linker probe: {linker_selftest()} checks of its retry and exit status hold")
            return 0
        codes = parse_error_codes(ERROR_H)
        if args.bless_codes:
            write_codes_table(CODES_TOML, codes)
            print(f"wrote {CODES_TOML.relative_to(REPO).as_posix()}:"
                  f" {len(codes)} codes. Review the diff.")
            return 0
        # R5.2, before any case runs: every expectation in the corpus is matched
        # on the number the compiler printed, so a renumber makes all of them
        # wrong at once and this is the one place that can say so.
        check_codes_table(codes, CODES_TOML)

        # R2.5. Derived before discovery, because a diff maps to selectors
        # through the table alone and reports the same way whether or not the
        # corpus can satisfy it.
        if args.since is not None:
            if args.selectors:
                raise SuiteError(
                    f"--since derives a selection from a diff, so it cannot be"
                    f" combined with selectors of your own"
                    f" ({', '.join(args.selectors)}): they are two answers to"
                    f" one question, and silently intersecting or unioning them"
                    f" would make the reported selection a lie")
            if args.coverage:
                raise SuiteError(
                    "--coverage reports on the whole corpus rather than on a"
                    " selection (R6.4), so --since has nothing to narrow")
            found = derive_selection(args.since)

        # --coverage reports on the whole corpus, so it must not step over a
        # broken group the way a scoped run may. Neither may a diff-driven run
        # that widened to everything.
        scoped = args.selectors
        if found is not None:
            scoped = [] if found.whole_suite else found.selectors
        discovered = discover(codes, [] if args.coverage else scoped)
        if found is None:
            scenarios = select(discovered, args.selectors)
        else:
            prune_selectors(found, discovered)
            if found.whole_suite:
                scenarios = discovered
            elif found.selectors:
                scenarios = select(discovered, found.selectors)
            else:
                scenarios = []
    except SuiteError as failure:
        print(f"error: {failure}", file=sys.stderr)
        return 2

    # Coverage is a property of the whole corpus, so it ignores the selection
    # rather than reporting a backlog against a fraction of it.
    if args.coverage:
        coverage_report(discovered, codes)
        return 0

    if found is not None:
        report_selection(found, scenarios, len(discovered))
        # A diff that selected nothing is an answer rather than a fault: the
        # report has just said which rules claimed the changed paths and what
        # each one claims. Running everything by accident is exactly what this
        # mode exists to avoid.
        if not scenarios:
            return 0
        print()

    if not scenarios:
        print("error: nothing to run", file=sys.stderr)
        return 2

    if args.list:
        list_cases(scenarios)
        return 0

    try:
        if args.build:
            build_compiler(args.conec)
        check_not_stale(args.conec, args.conestd, args.allow_stale)
    except SuiteError as failure:
        print(f"error: {failure}", file=sys.stderr)
        return 2

    runner = Runner(args, codes, Linker(args.conestd))
    work = [(s, spec) for s in scenarios for spec in s.runs]
    started = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        results = list(pool.map(lambda item: runner.run(*item), work))
    # Bless reads the same evidence a run asserts against, so it re-runs the
    # selection and then records instead of reporting (R4.2). Pass or fail is
    # not the question it answers -- what the compiler produced is.
    if args.bless:
        status = bless(results, scenarios, runner.by_number)
    else:
        status = report(results, scenarios)
        # The notes the compiler's rules are written in are part of the same
        # gate: a whole-suite run reads them (test/notecheck.py); a run of a
        # selection does not
        if not args.selectors and found is None and notecheck_main(["--quiet"]) != 0:
            status = status or 1
        # So is the JSON form of the diagnostics (test/diagjson_check.py)
        if not args.selectors and found is None:
            import diagjson_check
            for problem in diagjson_check.check(args.conec):
                print(f"--diag-format json: {problem}")
                status = status or 1
        # And so does the SPIR-V a package's test carries, compiled by this
        # compiler from kernels the same file holds
        if not args.selectors and found is None and check_embedded_kernels(args.conec) != 0:
            status = status or 1
        # and the examples in the texts of conec --explain
        if not args.selectors and found is None and explain_main(["--conec", str(args.conec)]) != 0:
            status = status or 1
    print(f"finished in {time.monotonic() - started:.1f}s")
    return no_link_status(results, args.allow_no_link, status)


if __name__ == "__main__":
    # A failure can quote a character the output's encoding has no byte for:
    # a Windows console's code page, or the locale's when output is piped.
    # Printing it would raise and lose the rest of the report, so such a
    # character is written as its escape (≠) instead. Every other
    # character is written as before.
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(errors="backslashreplace")
    sys.exit(main(sys.argv[1:]))
