#!/usr/bin/env python3
"""Congo, the Cone build tool, version 1.

    congo new <name> [--lib]          make a package folder
    congo build [--release]           build the package the current folder is in
    congo run [--release] [file.cone] [-- args...]
                                      build it (or one lone file) and run it
    congo test [name] [--release] [--bless]
                                      build the package, run each program in
                                      its tests/ and build each in examples/
    congo clean [file.cone]           delete what a build wrote
    congo publish [--registry URL]    point an index registry at this package's
                                      current commit
    congo update [--check | --rollback]
                                      bring an installed Cone to the newest
                                      release; say what is newest; or go back

build, run and test also take -D NAME or -D NAME=123 (TEMPORARY, a provisional
mechanism whose final design is open), passed to every conec compile.
They take --strip too: no debug info in any compile, and no PDB (a build
otherwise carries debug info, and on Windows its link writes a PDB beside
the .exe, for a profiler to read function names from).
They take --no-cache too: a compile is otherwise skipped where nothing it reads
has changed since it last succeeded in that build folder ("The build cache"),
and on Windows the environment vcvars64.bat sets is taken from the Congo home
(MsvcEnvironment).

CONGO DISCOVERS, THE COMPILER IS TOLD [Jon 23 Sep 2026]. Congo walks each
package's folders and reads each source file's header -- its leading comments,
its 'mod' line and its 'import' lines, and nothing after them; a module's
imports are those of its designated file, the one with the 'mod' line. It resolves every
import that names another package through the package-folder registries, orders
the packages so that each is built after what it imports (refusing an import
loop between packages, or between the modules of one), writes each package's BUILD DESCRIPTION into
build/<mode>/, compiles each package on its own with conec, and links the
objects with conestd, and with the C libraries the packages' [link] tables name,
into build/<mode>/<name>.exe, beside which it copies the DLLs their [link]
runtime lists name. The folder rules live here, in one place: conec never
searches for a file of a Congo build.

A package marked for the GPU (targets = ["native", "gpu"]) whose source holds
compute entry points ('fn @compute') is also compiled for the GPU [Jon 3 Oct
2026], into build/<mode>/<name>.spv, which is copied beside every program that
imports it; Congo first refuses any package it imports that is not marked.
A package's gpu/ folder, beside src/, is marked by being there: its modules
are submodules of the root, compiled into the package for the CPU and, without
src/, which they may not use, into the same .spv. The GPU compile is the one
exception to the rule above: every function on a GPU
is inlined into its kernel, so the packages a kernel calls into are compiled
from their source, which conec finds on its package search path.

A package is a folder holding congo.toml and src/<name>.cone, the root module's
designated file. A package that others import is compiled as a library, and
that compile GENERATES its INCLUDE FILE, build/<mode>/<name>.cone beside its
object: what an importer is compiled against in place of the package's source,
written by conec from the package's own text. Every dependent is compiled
against that generated file, core's and a C package's included, and never
against a file written by hand. An include file is a module file like any
other and may import [Jon 25 Sep]; each description's package lines, the
compile's whole dependency closure, are where those imports are found.

Python 3.11 or later, standard library only. README.md beside this file is the
user's guide.
"""

from __future__ import annotations

import argparse
import codecs
import concurrent.futures
import contextlib
import difflib
import errno
import hashlib
import json
import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import tomllib
import urllib.parse
import urllib.request
import zipfile
from dataclasses import dataclass, field
from pathlib import Path

IS_WINDOWS = os.name == "nt"
# The host's name in a platform's own expectation file: ``name.linux.out`` is
# what a test prints on Linux where the OS differs from the one ``name.out``
# pins (see ``expectation_file``)
HOST_OS = "windows" if IS_WINDOWS else ("macos" if sys.platform == "darwin" else "linux")
CONGO_DIR = Path(__file__).resolve().parent
# Congo lives at tools/congo/ in the Cone repository, beside packages/ and the
# compiler's build tree
REPO = CONGO_DIR.parent.parent
REPO_PACKAGES = REPO / "packages"
# The repository's own build of the compiler, where CLAUDE.md's build steps put it: build/x64-release on Windows
# and Linux, build/arm64-release on macOS (Apple silicon)
REPO_BUILD = REPO / "build" / ("arm64-release" if HOST_OS == "macos" else "x64-release")
HOMEBREW_LIB = Path(os.environ.get("HOMEBREW_PREFIX") or "/opt/homebrew") / "lib"     # Apple silicon's default
REPO_CONEC = REPO_BUILD / ("conec.exe" if IS_WINDOWS else "conec")
# The fetched-dependencies folder, which tools/deps/fetch.py fills and git
# ignores: one folder per dependency (deps/openssl/), where Congo looks for a
# runtime DLL after [link] paths. CONE_DEPS names another
REPO_DEPS = REPO / "deps"

MANIFEST = "congo.toml"
OBJ_EXT = ".obj" if IS_WINDOWS else ".o"
LTO_EXT = ".bc"      # what an --lto compile writes in place of an object
EXE_EXT = ".exe" if IS_WINDOWS else ""
PRELUDE = "core"
# What Windows ends a program with when a DLL it needs is not found
STATUS_DLL_NOT_FOUND = 0xC0000135


def hard_errors_to_status() -> None:
    """Windows only, once at start-up: the loader's missing-DLL dialog, and
    the other hard-error and file-open boxes, become an exit status.

    A program started without a DLL it needs would otherwise stop at a modal
    dialog on the desktop, waiting for a person. A child process inherits this
    process's error mode, so every program Congo starts (a test, an example,
    'congo run', the compiler) ends with the status instead (see 'dll_note').
    Running as the debuggee does not prevent the dialog; the error mode does.
    OR-ed into the mode already set, as SetErrorMode's documentation advises;
    no launch passes CREATE_DEFAULT_ERROR_MODE, which would undo this."""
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


# TEMPORARY, a provisional mechanism whose final design is open: each '-D NAME'
# or '-D NAME=123' given to build, run or test, passed to every conec compile of
# the build, the packages it imports included (conec's #defined, #define)
DEFINES: list[str] = []

# '--strip' given to build, run or test: conec is passed --strip for every compile
# of the build, and a Windows link writes no PDB. Without it every native build
# carries debug info, and a link on Windows writes a PDB beside the .exe
STRIP_DEBUG = [False]

# 'congo layout': conec is passed --layout for every compile of the build, and
# prints each struct and enum's size, alignment, field offsets and padding
LAYOUT = [False]

# A release build optimised across its packages (lto_wanted): every native compile
# writes ThinLTO bitcode (<name>.bc) in place of an object, and the link is
# preceded by conec's ThinLTO link of them all, whose objects the linker takes
LTO = [False]

# '--allmethods' given to build, run or test: every compile makes and checks every
# method of every generic type's instance, referred to or not (conec --allmethods)
ALL_METHODS = [False]
# Whether the warnings of library packages are shown too (--all-warnings)
ALL_WARNINGS = [False]

# '--sanitize=<kind>' (address, thread or leak) given to build, run or test: every
# package's compile passes it to conec (which marks each function it defines and,
# but under leak, checks their loads and stores), and the link takes
# -fsanitize=<kind>. leak only looks for lost blocks at exit. Linux only for now.
# Part of every compile's key (it is on conec's command line) and of the shared
# build folder's name
SANITIZE: list[str | None] = [None]
SANITIZE_KINDS = ("address", "thread", "leak")
# '--no-run' given to test: tests are built as a run builds them, and never run
NO_RUN = [False]
# '--clean-passed' given to test: a test or example that passed has its build
# folder deleted at once, so that a run over every package holds few of them
CLEAN_PASSED = [False]

NAME_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*\Z")
VERSION_RE = re.compile(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\Z")
OUTPUTS = ("executable", "library")
# What [package] targets may name: the machine Congo runs on, and the GPU
TARGETS = ("native", "gpu")
# A GPU build's target: SPIR-V for Vulkan 1.3, whose compute entry points are
# the kernels gpuwork loads
GPU_TRIPLE = "spirv1.6-unknown-vulkan1.3"
SPV_EXT = ".spv"
# A package's folder of GPU modules, beside src/: the folder is the marking
GPU_FOLDER = "gpu"

# The words the compiler's lexer never reads as a name: its keywords and the
# words it reserves for features not built yet (compiler/c/parser/lexer.c,
# keywordInit), and the permissions (compiler/c/corelib/corelib.c). None can
# name a package or a module. The language refuses one on a 'mod' line, and a
# build description writes each module's name bare, read by the compiler's
# lexer, so one there makes the description malformed (ErrorBuildDesc) instead
# of being reported against the file. test_congo.py checks these against the
# compiler's own lists
KEYWORDS = frozenset((
    "include import extern trust pub static macro fn overload const alias typedef struct unionc mod"
    " actor trait extends mixin use but enum return with if else case match"
    " while each in by break continue as is into inline where new trynew try await yield selfactor async"
    " void nil null true false undef using let var").split())
RESERVED = frozenset((
    "baseurl context selfmethod throw catch spawn"
    ).split())
PERMISSIONS = frozenset("uni mut imm ro mut1 opaq".split())


def name_fault(name: str) -> str | None:
    """Why a word cannot name a package or a module, or None where it can."""
    if not NAME_RE.match(name):
        return "is not a Cone name: a letter or '_', then letters, digits or '_'"
    if name in KEYWORDS:
        return "is a Cone keyword, and a keyword cannot name a package or a module"
    if name in RESERVED:
        return ("is reserved for a Cone feature not built yet, and cannot name a package"
                " or a module")
    if name in PERMISSIONS:
        return "is a Cone permission, and a permission cannot name a package or a module"
    return None


class CongoError(Exception):
    """A failure Congo reports as one message and exit status 1."""


class MissingLibrary(CongoError):
    """A link that failed because this machine lacks a C library, or its DLL,
    that a package of the build links. build and run report it as any failure;
    test skips the program, saying 'needs', and counts it skipped."""

    def __init__(self, message: str, needs: str):
        super().__init__(message)
        self.needs = needs


def say(verb: str, rest: str) -> None:
    """One progress line, Cargo's shape: a right-aligned verb, then what."""
    print(f"{verb:>12} {rest}", flush=True)


def shown(path: Path) -> str:
    """A path as a message shows it: relative to here where it is below here."""
    try:
        return str(path.relative_to(Path.cwd()))
    except ValueError:
        return str(path)


# ---------------------------------------------------------------------------
# The manifest
# ---------------------------------------------------------------------------

@dataclass
class Package:
    """One package of a build: from its manifest, or a lone file standing as one."""
    name: str
    version: str | None
    output: str
    root: Path            # the package folder; a lone file's own folder
    src: Path             # the root module's designated file
    lone: bool = False
    libraries: list[str] = field(default_factory=list)    # [link] libraries
    link_paths: list[Path] = field(default_factory=list)  # [link] paths, absolute
    runtime: list[str] = field(default_factory=list)      # [link] runtime: DLLs, bare names
    natives: list["Native"] = field(default_factory=list)  # [native.<name>], as they are on this system
    gpu: bool = False    # [package] targets names "gpu": it may be compiled for the GPU
    quiet: list[str] = field(default_factory=list)       # [package] quiet: tests run alone, last
    os: list[str] = field(default_factory=lambda: list(DEFAULT_OS))  # [package] os: the systems it claims
    reaches: list[str] = field(default_factory=list)  # [package] reaches: the heavy packages its library may reach
    cnmalloc: bool = True   # [build] cnmalloc = false: no program of the package links cnmalloc on Windows
    no_cnmalloc: list[str] = field(default_factory=list)  # [build] nocnmalloc: tests (and examples) that link without it

    @property
    def all_libraries(self) -> list[str]:
        """The C libraries it names: [link]'s, then each native library's."""
        return [*self.libraries, *(lib for n in self.natives for lib in n.libraries)]

    @property
    def hand_include(self) -> Path:
        """Where an include file written by hand used to sit, <name>.cone at the
        package root. Congo no longer reads one, and says so where it finds one."""
        return self.root / f"{self.name}.cone"

    @property
    def key(self) -> str:
        """What the build's tables are keyed by: a package's name, but for a
        lone file, a program. Its module is named by its own 'mod' line and may
        be named like a package it imports, directly or through another
        (Bug 24); a program's module is not a package, so the two never share
        a key."""
        return f"{self.name}#program" if self.lone else self.name

    def label(self) -> str:
        return f"{self.name} v{self.version}" if self.version else self.name


# A C library as the linker is told it, without its prefix or suffix: SDL3 is
# SDL3.lib on Windows and -lSDL3 (libSDL3.a or .so) elsewhere
LIBRARY_RE = re.compile(r"[A-Za-z0-9_][A-Za-z0-9_.+-]*\Z")
LIBRARY_SUFFIXES = (".lib", ".a", ".so", ".dylib", ".dll")


LINK_KEYS = ("libraries", "paths", "runtime")
LINK_SYSTEMS = ("windows", "linux", "macos")
DEFAULT_OS = ("windows", "linux")      # [package] os where it is not written
# The libraries every system has. A package linking any other is heavy
# (tools/platforms/package_platforms.py) and a machine may lack it, where test
# skips what needs it; one of these missing is a broken toolchain
OS_LIBRARIES = frozenset("ws2_32 ntdll advapi32 shell32 synchronization crypt32 dl".split())
# How each linker names a library it could not find
MISSING_LIBRARY_RES = (
    re.compile(r"cannot open (?:input )?file '([^']+)\.lib'", re.I),   # link.exe, LNK1181 and LNK1104
    re.compile(r"cannot find -l([\w+-]+(?:\.[\w+-]+)*)"),             # GNU ld and gold
    re.compile(r"unable to find library -l([\w+-]+(?:\.[\w+-]+)*)"),  # lld
    re.compile(r"library not found for -l([\w+-]+(?:\.[\w+-]+)*)"),   # Apple ld, older
    re.compile(r"library '([\w+.-]+)' not found"),                    # Apple ld
)


def missing_library(said: str, packages: list["Package"]) -> tuple[str, str] | None:
    """The package and library of a link that failed for want of a library, not
    one of OS_LIBRARIES, that a package of the build names: the first package
    that names it, the packages given dependencies first. None otherwise."""
    absent = {Path(name).name.lower() for rx in MISSING_LIBRARY_RES for name in rx.findall(said)}
    for pkg in packages:
        for lib in pkg.all_libraries:
            if lib.lower() in absent and lib.lower() not in OS_LIBRARIES:
                return pkg.name, lib
    return None


def read_link_keys(path: Path, table: dict,
                   label: str) -> tuple[list[str], list[Path], list[str]]:
    """The keys of [link], or of one system's section of it: the C libraries a
    program using this package must be linked with, folders to search for them,
    relative to the package folder, and the DLLs the program needs beside it to
    run, which Congo copies there. label is the table's name in a message."""
    for key, value in table.items():
        if key in LINK_KEYS:
            continue
        if isinstance(value, dict):
            raise CongoError(f"{path}: {label[:-1]}.{key}] is not a link section; the sections are"
                             " [link.windows], [link.linux] and [link.macos]")
        raise CongoError(f"{path}: '{key}' is not a {label} key; the keys are"
                         " libraries, paths and runtime")
    libraries, paths = table.get("libraries", []), table.get("paths", [])
    runtime = table.get("runtime", [])
    for key, value in (("libraries", libraries), ("paths", paths), ("runtime", runtime)):
        if not isinstance(value, list) or not all(isinstance(v, str) for v in value):
            raise CongoError(f"{path}: {label} {key} must be a list of strings")
    for lib in libraries:
        if not LIBRARY_RE.match(lib) or lib.lower().endswith(LIBRARY_SUFFIXES):
            raise CongoError(f"{path}: {label} library \"{lib}\" must be the library's bare"
                             " name, such as \"SDL3\": no folder, prefix or suffix, which"
                             " Congo adds for the linker (and paths says where to look)")
    for dll in runtime:
        if not LIBRARY_RE.match(dll) or dll.lower().endswith(LIBRARY_SUFFIXES):
            raise CongoError(f"{path}: {label} runtime \"{dll}\" must be the DLL's bare"
                             " name, such as \"SDL3\" for SDL3.dll: no folder or suffix,"
                             " which Congo adds")
    folders = []
    for entry in paths:
        folder = Path(os.path.expandvars(os.path.expanduser(entry)))
        folders.append((folder if folder.is_absolute() else path.parent / folder).resolve())
    return libraries, folders, runtime


def read_link(path: Path, table: object,
              system: str = HOST_OS) -> tuple[list[str], list[Path], list[str]]:
    """[link] and the section for this system, [link.windows], [link.linux] or
    [link.macos]: the plain table applies on every system, and the system's own
    section adds to it, each list after the plain one's. A section for another
    system is read, so that a mistake in it is found on every machine, and
    contributes nothing."""
    if not isinstance(table, dict):
        raise CongoError(f"{path}: [link] must be a table, with libraries, paths and"
                         " runtime")
    plain = {k: v for k, v in table.items() if k not in LINK_SYSTEMS}
    libraries, folders, runtime = read_link_keys(path, plain, "[link]")
    for name in LINK_SYSTEMS:
        if name not in table:
            continue
        section = table[name]
        if not isinstance(section, dict):
            raise CongoError(f"{path}: [link] {name} must be a table: write it as"
                             f" [link.{name}]")
        more = read_link_keys(path, section, f"[link.{name}]")
        if name == system:
            libraries, folders, runtime = (libraries + more[0], folders + more[1],
                                           runtime + more[2])
    return libraries, folders, runtime


# ---------------------------------------------------------------------------
# [native.<name>]: the native libraries a package needs, by name and version
# ---------------------------------------------------------------------------
#
# A package names each native library it needs and the least version it works
# with, and never holds a copy: the system's is used where there is one new
# enough, else the download the manifest pins by hash (resolve_native). The
# [link] tables stay, for the OS's own libraries and whatever is not moved yet.

NATIVE_KEYS = ("libraries", "paths", "runtime", "pkgconfig", "install")
NATIVE_FETCH_KEYS = ("url", "version", "sha256", "files", "root", "paths", "signer")
FETCH_SCHEMES = ("http", "https", "file")
SHA256_RE = re.compile(r"[0-9a-f]{64}\Z")
NATIVE_VERSION_RE = re.compile(r"[0-9][A-Za-z0-9._+-]*\Z")


@dataclass
class Fetch:
    """A pinned download: where it is, the version it is, and its SHA-256: of
    one archive (sha256, url its address), or of each file (files, url the
    folder they are in)."""
    url: str
    version: str
    sha256: str | None = None
    files: dict[str, str] = field(default_factory=dict)
    root: str = ""                 # the folder inside the archive that holds what is wanted
    paths: list[str] = field(default_factory=lambda: ["."])   # folders of it with libraries and DLLs
    signer: str | None = None      # Windows: the organisation that signed each fetched DLL


@dataclass
class Native:
    """One native library of a package, as its manifest says it for one system."""
    name: str
    version: str                   # the least version the package works with
    licence: str
    libraries: list[str] = field(default_factory=list)
    paths: list[Path] = field(default_factory=list)       # absolute
    runtime: list[str] = field(default_factory=list)
    pkgconfig: str = ""            # the pkg-config module; "" none
    install: str = ""              # what to say when the system lacks it
    fetch: Fetch | None = None


def version_numbers(text: str) -> tuple[int, ...]:
    """The numbers of a version, '3.0.13' as (3, 0, 13), '1.1.1w' as (1, 1, 1)."""
    return tuple(int(n) for n in re.findall(r"\d+", text))


def version_at_least(found: str, wanted: str) -> bool:
    """Whether the version found is the version wanted or a later one."""
    a, b = version_numbers(found), version_numbers(wanted)
    width = max(len(a), len(b))
    return a + (0,) * (width - len(a)) >= b + (0,) * (width - len(b))


def read_fetch(path: Path, label: str, table: object, wanted: str) -> Fetch:
    """A [native.<name>.<system>.fetch] table: url, version, and a sha256 (an
    archive) or a files list of "<sha256>  <name>"; root, paths and signer are
    optional."""
    if not isinstance(table, dict):
        raise CongoError(f"{path}: {label} must be a table, with url, version and sha256 or files")
    for key in table:
        if key not in NATIVE_FETCH_KEYS:
            raise CongoError(f"{path}: '{key}' is not a {label} key; the keys are"
                             f" {', '.join(NATIVE_FETCH_KEYS)}")
    url, version = table.get("url"), table.get("version")
    if not isinstance(url, str) or url.split(":", 1)[0] not in FETCH_SCHEMES or ":" not in url:
        raise CongoError(f"{path}: {label} url must be an http, https or file address")
    if not isinstance(version, str) or not NATIVE_VERSION_RE.match(version):
        raise CongoError(f"{path}: {label} version must be the version the download is,"
                         " such as \"3.5.9\"")
    if not version_at_least(version, wanted):
        raise CongoError(f"{path}: {label} version {version} is older than the version"
                         f" {wanted} the package wants")
    sha256, files = table.get("sha256"), table.get("files")
    if (sha256 is None) == (files is None):
        raise CongoError(f"{path}: {label} needs sha256 (the one archive at url) or a files"
                         " list of \"<sha256>  <name>\" (url is then the folder they are in), not both")
    if sha256 is not None and (not isinstance(sha256, str) or not SHA256_RE.match(sha256)):
        raise CongoError(f"{path}: {label} sha256 must be the 64 hex digits (lower case) of the"
                         " download's SHA-256")
    names = {}
    if files is not None:
        if not isinstance(files, list) or not files or not all(isinstance(f, str) for f in files):
            raise CongoError(f"{path}: {label} files must be a list of \"<sha256>  <name>\","
                             " one for each file")
        for entry in files:
            digest, _, name = entry.partition(" ")
            name = name.strip()
            if (not SHA256_RE.match(digest) or Path(name).name != name
                    or name in ("", ".", "..") or " " in name or name in names):
                raise CongoError(f"{path}: {label} files: \"{entry}\" must be a file's SHA-256"
                                 " (64 lower case hex digits), a space, and its name (no folder),"
                                 " each file once")
            names[name] = digest
        url = url if url.endswith("/") else url + "/"
    root, folders = table.get("root", ""), table.get("paths", ["."])
    if not isinstance(root, str) or not isinstance(folders, list) or not all(
            isinstance(p, str) for p in folders):
        raise CongoError(f"{path}: {label} root must be a string and paths a list of strings")
    for inside in (root, *folders):
        if Path(inside).is_absolute() or ".." in Path(inside).parts:
            raise CongoError(f"{path}: {label} root and paths are folders inside the download:"
                             f" \"{inside}\" is not")
    signer = table.get("signer")
    if signer is not None and not isinstance(signer, str):
        raise CongoError(f"{path}: {label} signer must be the signing organisation's name")
    return Fetch(url, version, sha256, names, root, folders or ["."], signer)


def read_natives(path: Path, table: object, system: str = HOST_OS) -> list[Native]:
    """The [native] tables of a manifest, as they are for one system: each
    [native.<name>] holds version and licence (both required), and the keys of
    NATIVE_KEYS for every system; [native.<name>.windows], .linux and .macos
    add to them for that system and may hold a fetch table. Every system's
    section is read, so that a mistake in it is found on every machine."""
    if not isinstance(table, dict):
        raise CongoError(f"{path}: [native] holds one table for each library, [native.<name>]")
    found = []
    for name, entry in table.items():
        label = f"[native.{name}]"
        if not NAME_RE.match(name):
            raise CongoError(f"{path}: {label}: a native library's name must be a Cone name,"
                             " such as \"openssl\"")
        if not isinstance(entry, dict):
            raise CongoError(f"{path}: {label} must be a table, with version, licence and the"
                             " libraries")
        plain = {k: v for k, v in entry.items() if k not in LINK_SYSTEMS}
        for key, value in plain.items():
            if key not in ("version", "licence", *NATIVE_KEYS):
                if isinstance(value, dict):
                    raise CongoError(f"{path}: [native.{name}.{key}] is not a system section; the"
                                     " sections are windows, linux and macos")
                raise CongoError(f"{path}: '{key}' is not a {label} key; the keys are version,"
                                 f" licence, {', '.join(NATIVE_KEYS)}")
        version, licence = plain.get("version"), plain.get("licence")
        if not isinstance(version, str) or not NATIVE_VERSION_RE.match(version):
            raise CongoError(f"{path}: {label} needs a version, the least the package works"
                             " with, such as \"3.5\"")
        if not isinstance(licence, str) or not licence.strip():
            raise CongoError(f"{path}: {label} needs a licence, such as \"Apache-2.0\"")
        parts = [(label, plain, None)]
        for system_name in LINK_SYSTEMS:
            if system_name not in entry:
                continue
            section = entry[system_name]
            if not isinstance(section, dict):
                raise CongoError(f"{path}: {label} {system_name} must be a table: write it as"
                                 f" [native.{name}.{system_name}]")
            for key in section:
                if key not in (*NATIVE_KEYS, "fetch"):
                    raise CongoError(f"{path}: '{key}' is not a [native.{name}.{system_name}] key;"
                                     f" the keys are {', '.join(NATIVE_KEYS)} and fetch")
            parts.append((f"[native.{name}.{system_name}]", section, system_name))
        native = Native(name, version, licence.strip(), pkgconfig=name)
        for part_label, part, part_system in parts:
            links = read_link_keys(path, {k: v for k, v in part.items() if k in LINK_KEYS},
                                   part_label)
            for key in ("pkgconfig", "install"):
                if key in part and not isinstance(part[key], str):
                    raise CongoError(f"{path}: {part_label} {key} must be a string")
            fetch = (read_fetch(path, f"{part_label[:-1]}.fetch]", part["fetch"], version)
                     if "fetch" in part else None)
            if part_system not in (None, system):
                continue
            native.libraries += links[0]
            native.paths += links[1]
            native.runtime += links[2]
            native.pkgconfig = part.get("pkgconfig", native.pkgconfig)
            native.install = part.get("install", native.install)
            native.fetch = fetch or native.fetch
        found.append(native)
    return found



def read_manifest(path: Path) -> Package:
    """congo.toml: a [package] table with name, version and output, and, for a
    package that needs C libraries linked, a [link] table and a section of it
    for each system that needs more (read_link).

    There is no dependencies section: the imports in the source are the
    dependency list, and the registries say where each one is [Jon 23 Sep]."""
    try:
        data = tomllib.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, tomllib.TOMLDecodeError) as exc:
        raise CongoError(f"{path}: cannot read the manifest: {exc}") from None
    for key in data:
        if key not in ("package", "link", "native", "build"):
            extra = (" There is no dependencies section: a package's imports are its"
                     " dependencies." if key == "dependencies" else "")
            raise CongoError(f"{path}: [{key}] is not part of a Congo manifest, which"
                             f" holds [package], [link], [native] and [build].{extra}")
    table = data.get("package")
    if not isinstance(table, dict):
        raise CongoError(f"{path}: the manifest needs a [package] table with name,"
                         " version and output")
    for key in table:
        if key not in ("name", "version", "output", "targets", "quiet", "os", "reaches"):
            raise CongoError(f"{path}: '{key}' is not a [package] key; the keys are"
                             " name, version, output, targets, quiet, os and reaches")
    name, version, output = table.get("name"), table.get("version"), table.get("output")
    if not isinstance(name, str) or not NAME_RE.match(name):
        raise CongoError(f"{path}: [package] name must be a Cone name, such as \"hello\"")
    if name_fault(name):
        raise CongoError(f"{path}: [package] name '{name}' {name_fault(name)}; choose another")
    if not isinstance(version, str) or not VERSION_RE.match(version):
        raise CongoError(f"{path}: [package] version must be MAJOR.MINOR.PATCH, such as"
                         " \"0.1.0\"")
    if output not in OUTPUTS:
        raise CongoError(f"{path}: [package] output must be \"executable\" or \"library\"")
    gpu = read_targets(path, table.get("targets", ["native"]), output)
    quiet = table.get("quiet", [])
    if not isinstance(quiet, list) or not all(isinstance(q, str) for q in quiet):
        raise CongoError(f"{path}: [package] quiet must be a list of test names, such as"
                         " [\"pipeline\"]")
    systems = table.get("os", list(DEFAULT_OS))
    if (not isinstance(systems, list) or not systems
            or not all(isinstance(o, str) and o in LINK_SYSTEMS for o in systems)):
        raise CongoError(f"{path}: [package] os must be a list of the systems the package"
                         " runs on, from \"windows\", \"linux\" and \"macos\", such as"
                         " [\"windows\"]")
    reaches = table.get("reaches", [])
    if not isinstance(reaches, list) or not all(isinstance(r, str) and NAME_RE.match(r)
                                                for r in reaches):
        raise CongoError(f"{path}: [package] reaches must be a list of package names, such as"
                         " [\"sdl\"]")
    libraries, link_paths, runtime = (read_link(path, data["link"]) if "link" in data
                                      else ([], [], []))
    natives = [n for n in read_natives(path, data["native"]) if n.libraries] if "native" in data else []
    build_table = data.get("build", {})
    if not isinstance(build_table, dict):
        raise CongoError(f"{path}: [build] must be a table")
    for key in build_table:
        if key not in ("cnmalloc", "nocnmalloc"):
            raise CongoError(f"{path}: '{key}' is not a [build] key; the keys are cnmalloc"
                             " and nocnmalloc")
    use_cn = build_table.get("cnmalloc", True)
    if not isinstance(use_cn, bool):
        raise CongoError(f"{path}: [build] cnmalloc must be true or false")
    no_cn = build_table.get("nocnmalloc", [])
    if not isinstance(no_cn, list) or not all(isinstance(q, str) for q in no_cn):
        raise CongoError(f"{path}: [build] nocnmalloc must be a list of test names, such as"
                         " [\"alloc\"]")
    root = path.parent.resolve()
    return Package(name, version, output, root, root / "src" / f"{name}.cone",
                   libraries=libraries, link_paths=link_paths, runtime=runtime, natives=natives,
                   gpu=gpu,
                   quiet=list(quiet), os=list(systems), reaches=list(reaches),
                   cnmalloc=use_cn, no_cnmalloc=list(no_cn))


def read_targets(path: Path, targets: object, output: str) -> bool:
    """[package] targets: what the package may be compiled for, "native" (the
    machine Congo runs on) and "gpu"; ["native"] where it is not written.
    Whether it names "gpu": GPU compatibility is declared per package, and a
    GPU build refuses a package that is not marked [Jon 3 Oct 2026]. The
    spelling is a placeholder."""
    if not isinstance(targets, list) or not all(isinstance(t, str) for t in targets):
        raise CongoError(f"{path}: [package] targets must be a list of targets, such as"
                         " [\"native\", \"gpu\"]")
    for target in targets:
        if target not in TARGETS:
            raise CongoError(f"{path}: [package] targets names \"{target}\", which is not a"
                             " target; the targets are \"native\" and \"gpu\"")
    if "native" not in targets:
        raise CongoError(f"{path}: [package] targets must name \"native\": a package built"
                         " for the GPU alone is not built yet")
    if "gpu" in targets and output != "library":
        raise CongoError(f"{path}: [package] targets names \"gpu\", and an executable is"
                         " not built for the GPU: put its kernels in its gpu/ folder, or in a"
                         " library package it imports")
    return "gpu" in targets


def find_manifest(start: Path) -> Path | None:
    """The nearest congo.toml in this folder or one above it."""
    for folder in (start, *start.parents):
        candidate = folder / MANIFEST
        if candidate.is_file():
            return candidate
    return None


# ---------------------------------------------------------------------------
# The header scan
# ---------------------------------------------------------------------------

@dataclass
class Import:
    name: str | None      # None for a quoted path
    written: str          # as written, for messages
    file: Path
    line: int

    def where(self) -> str:
        return f"{shown(self.file)}:{self.line}"


@dataclass
class Header:
    mod: str | None       # the name on the 'mod' line, or None where there is none
    imports: list[Import]
    extends: Import | None = None   # 'mod a extends b': b, where the line says so
    c: bool = False       # 'mod @c ...': a C-named module


class HeaderTokens:
    """Just enough of Cone's lexer for a file's header: names, strings and single
    punctuation, with white space and comments (line, and nested block) passed
    over. A malformed token ends the header, and the compiler reports it."""

    def __init__(self, text: str):
        self.text = text.lstrip("\ufeff")
        self.pos = 0
        self.line = 1
        self.ahead: list[tuple[str, str, int]] = []

    def _skip(self) -> None:
        text, n = self.text, len(self.text)
        while self.pos < n:
            ch = text[self.pos]
            if ch == "\n":
                self.line += 1
                self.pos += 1
            elif ch in " \t\r\f\v":
                self.pos += 1
            elif text.startswith("//", self.pos):
                end = text.find("\n", self.pos)
                self.pos = n if end < 0 else end
            elif text.startswith("/*", self.pos):
                nest, self.pos = 1, self.pos + 2
                while self.pos < n and nest:
                    if text.startswith("*/", self.pos):
                        nest, self.pos = nest - 1, self.pos + 2
                    elif text.startswith("/*", self.pos):
                        nest, self.pos = nest + 1, self.pos + 2
                    else:
                        if text[self.pos] == "\n":
                            self.line += 1
                        self.pos += 1
            else:
                return

    def _read(self) -> tuple[str, str, int]:
        self._skip()
        text, start, line = self.text, self.pos, self.line
        if start >= len(text):
            return ("eof", "", line)
        ch = text[start]
        if ch.isalpha() or ch == "_":
            end = start + 1
            while end < len(text) and (text[end].isalnum() or text[end] == "_"):
                end += 1
            self.pos = end
            return ("name", text[start:end], line)
        if ch == '"':
            end = start + 1
            while end < len(text) and text[end] not in '"\n':
                end += 2 if text[end] == "\\" else 1
            self.pos = min(end + 1, len(text))
            return ("string", text[start + 1:end], line)
        self.pos = start + 1
        return ("punct", ch, line)

    def peek(self, k: int = 0) -> tuple[str, str, int]:
        while len(self.ahead) <= k:
            self.ahead.append(self._read())
        return self.ahead[k]

    def next(self) -> tuple[str, str, int]:
        tok = self.peek()
        self.ahead.pop(0)
        return tok

    def is_name(self, word: str, k: int = 0) -> bool:
        kind, value, _ = self.peek(k)
        return kind == "name" and value == word

    def skip_statement(self) -> None:
        """Pass over the rest of a statement: up to its ';', with any brackets in
        it (a 'use { ... }' block) balanced."""
        depth = 0
        while True:
            kind, value, _ = self.next()
            if kind == "eof":
                return
            if kind == "punct":
                if value in "({[":
                    depth += 1
                elif value in ")}]":
                    depth -= 1
                elif value == ";" and depth <= 0:
                    return


def scan_header(path: Path) -> Header:
    """A source file's header: comments, then its 'mod' line, then its 'import'
    lines, and then Congo stops reading.

    The 'mod' line is 'mod name', optionally 'pub' before and '@c' or '@c(...)'
    after the keyword, and a generic module's '[T, ...]' after the name, then
    whatever clauses follow: 'extends' is read, since it
    is a dependency like an import, and 'is' and 'use' are passed over. 'mod
    trait' declares a module trait and is not a 'mod' line. An
    'import' is 'import name' or 'import "path"', optionally with 'pub', and
    whatever 'as' and 'use' clause follow: the name read is the package's,
    whatever name 'as' binds it under."""
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        raise CongoError(f"readFile {path}: {exc.strerror or exc}") from None
    toks = HeaderTokens(text)
    mod = None
    extends = None
    c_named = False
    k = 1 if toks.is_name("pub") else 0
    if toks.is_name("mod", k) and not toks.is_name("trait", k + 1):
        for _ in range(k + 1):
            toks.next()
        if toks.peek()[:2] == ("punct", "@"):
            toks.next()
            c_named = toks.next()[:2] == ("name", "c")
            if toks.peek()[:2] == ("punct", "("):
                while toks.peek()[0] != "eof" and toks.next()[:2] != ("punct", ")"):
                    pass
        kind, value, _ = toks.peek()
        if kind == "name":
            mod = value
            toks.next()
            # A generic module's type parameters, 'mod stack[T]', come before
            # its clauses
            if toks.peek()[:2] == ("punct", "["):
                while toks.peek()[0] != "eof" and toks.next()[:2] != ("punct", "]"):
                    pass
            if toks.is_name("extends"):
                toks.next()
                kind, value, line = toks.peek()
                if kind == "name":
                    extends = Import(value, value, path, line)
        toks.skip_statement()
    imports: list[Import] = []
    while True:
        k = 1 if toks.is_name("pub") else 0
        if not toks.is_name("import", k):
            break
        for _ in range(k + 1):
            toks.next()
        kind, value, line = toks.peek()
        if kind == "name":
            imports.append(Import(value, value, path, line))
        elif kind == "string":
            imports.append(Import(None, f'"{value}"', path, line))
        toks.skip_statement()
    return Header(mod, imports, extends, c_named)


def tree_shape(module: Module):
    """What a description is written from: a module's name, files, imports,
    extends and, in turn, its children's."""
    return (module.name, [str(f) for f in module.files], [i.written for i in module.imports],
            module.extends.written if module.extends else None,
            [tree_shape(c) for c in module.children])


def check_scan_current(pkg: Package, tree: Module) -> None:
    """Refuse a package whose source has changed since Congo scanned it. A build
    scans every package first and compiles them in turn; a long one reading its
    packages from a folder a merge updates meanwhile (row 1537: a build of
    pegasusserver begun before env gained 'import path') would otherwise write
    a description from the old scan and fail in the compiler with 'the build
    description provides nothing for import path', which names no cause."""
    if tree_shape(scan_package(pkg)) != tree_shape(tree):
        raise CongoError(f"package {pkg.name}: its source ({shown(pkg.root)}) has changed"
                         f" since Congo read it at the start of this build, so the build"
                         f" description Congo wrote from it would not match the source;"
                         f" something updated the package while the build ran. Build again")


def holds_kernel(path: Path) -> bool:
    """Whether a source file declares a compute entry point, 'fn @compute':
    read to its end with the header scan's tokens, so that one written in a
    comment or a string does not count."""
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        raise CongoError(f"readFile {path}: {exc.strerror or exc}") from None
    toks = HeaderTokens(text)
    before = [("eof", ""), ("eof", "")]
    while True:
        kind, value, _ = toks.next()
        if kind == "eof":
            return False
        if before == [("name", "fn"), ("punct", "@")] and (kind, value) == ("name", "compute"):
            return True
        before = [before[1], (kind, value)]


# ---------------------------------------------------------------------------
# The module tree of one package
# ---------------------------------------------------------------------------

@dataclass
class Module:
    name: str
    files: list[Path] = field(default_factory=list)
    children: list["Module"] = field(default_factory=list)
    imports: list[Import] = field(default_factory=list)
    extends: Import | None = None     # from the 'mod' line of its first file
    gpu: bool = False     # in the package's gpu/ folder, at any depth: compiled for the GPU too

    def add_imports(self, header: Header) -> None:
        if header.extends is not None and self.extends is None:
            self.extends = header.extends
        for imp in header.imports:
            if not any(imp.written == seen.written for seen in self.imports):
                self.imports.append(imp)

    def walk(self, parent: "Module | None" = None):
        yield self, parent
        for child in self.children:
            yield from child.walk(self)


def cone_files(folder: Path) -> tuple[list[Path], list[Path]]:
    """A folder's .cone files and its subfolders, each by name."""
    entries = sorted(folder.iterdir(), key=lambda p: p.name)
    files = [p for p in entries if p.is_file() and p.suffix == ".cone"]
    folders = [p for p in entries if p.is_dir()]
    return files, folders


def scan_folder_module(name: str, folder: Path, designated: Path) -> Module:
    """A module folder, by the rules the compiler's own folder sweep follows
    (compiler/c/doc/nodes/module.md, "The folder tree"): the designated file,
    then the folder's other files by name, then each organisational subfolder's
    files at any depth. A file that opens with its own 'mod' line is a one-file
    submodule, and a subfolder holding its designated file is a submodule."""
    module = Module(name, [designated])
    module.add_imports(scan_header(designated))
    files, folders = cone_files(folder)
    for file in files:
        if file == designated:
            continue
        header = scan_header(file)
        if header.mod is not None:
            if name_fault(file.stem):
                raise CongoError(f"{file}: a one-file module is named by its file:"
                                 f" '{file.stem}' {name_fault(file.stem)}; rename the file"
                                 f" and its 'mod' line")
            child = Module(file.stem, [file])
            child.add_imports(header)
            module.children.append(child)
        else:
            # No 'mod' line, so no imports: a module's imports are all in its
            # designated file [Jon 23 Sep], and the compiler refuses any here
            module.files.append(file)
    for sub in folders:
        if sub.name == "build":
            continue
        inner = sub / f"{sub.name}.cone"
        if inner.is_file():
            if name_fault(sub.name):
                raise CongoError(f"{inner}: a module folder names its module:"
                                 f" '{sub.name}' {name_fault(sub.name)}; rename the folder,"
                                 f" its designated file and its 'mod' line")
            module.children.append(scan_folder_module(sub.name, sub, inner))
        else:
            scan_organisational(module, sub)
    module.children.sort(key=lambda m: m.name)
    return module


def scan_organisational(module: Module, folder: Path) -> None:
    """An organisational folder's files join the module around it, at any depth.
    A module cannot sit there, since a module sits directly in its parent's folder."""
    files, folders = cone_files(folder)
    for file in files:
        header = scan_header(file)
        if header.mod is not None:
            raise CongoError(f"{file}: a file opening with 'mod' is a module, and a module"
                             f" must sit directly in its parent module's folder, not in"
                             f" the organisational folder {folder}")
        # Like any file of the module but its designated one, it has no imports
        module.files.append(file)
    for sub in folders:
        if (sub / f"{sub.name}.cone").is_file():
            raise CongoError(f"{sub / (sub.name + '.cone')}: a module must sit directly in"
                             f" its parent module's folder, not in the organisational"
                             f" folder {folder}")
        scan_organisational(module, sub)


def scan_package(pkg: Package) -> Module:
    """The package's module tree. A package's root module is src/, whose
    designated file is src/<name>.cone -- the package's name standing in for the
    folder's [Jon 23 Sep], which the compiler's own sweep would not see, since
    'src' is not 'name'. Congo lists the files, so the compiler never sweeps.
    A lone file is a module of its own and nothing beside it joins."""
    if not pkg.src.is_file():
        raise CongoError(f"package {pkg.name} has no {shown(pkg.src)}: a package's root"
                         f" module is src/<name>.cone, named as its manifest names it")
    if pkg.lone:
        module = Module(pkg.name, [pkg.src])
        module.add_imports(scan_header(pkg.src))
        return module
    tree = scan_folder_module(pkg.name, pkg.src.parent, pkg.src)
    if (pkg.root / GPU_FOLDER).is_dir():
        scan_gpu_folder(pkg, tree)
    return tree


def scan_gpu_folder(pkg: Package, tree: Module) -> None:
    """A package's gpu/ folder, beside src/ [Jon 3 Oct 2026]: Cone source that
    runs on the GPU, the folder itself the marking. It holds submodules of the
    package's root module, each laid out as it would be in src/: a file opening
    with its own 'mod' line is a module of one file, named for the file, and a
    subfolder holding its designated file is a module folder, scanned by the
    usual rules. src/ reaches them as it reaches any submodule, by name; they
    are compiled for the CPU as part of the package, and for the GPU, without
    src/, into the package's one .spv. A file with no 'mod' line would join no
    module there, and a folder with no designated file would organise
    nothing, so each is refused."""
    folder = pkg.root / GPU_FOLDER
    if pkg.gpu:
        raise CongoError(f"{folder}: {pkg.name} is marked for the GPU (targets = [\"native\","
                         f" \"gpu\"]), so all of it is compiled for the GPU already; a gpu/"
                         f" folder is for a package that is not: move gpu/'s modules into"
                         f" src/, or take \"gpu\" out of targets")
    files, folders = cone_files(folder)
    found: list[Module] = []
    for file in files:
        header = scan_header(file)
        if header.mod is None:
            raise CongoError(f"{file}: a file in gpu/ opens with its own 'mod' line, as a"
                             f" module of one file named for the file: gpu/ holds the"
                             f" package's GPU modules, and a file with no 'mod' line would"
                             f" join none")
        if name_fault(file.stem):
            raise CongoError(f"{file}: a one-file module is named by its file:"
                             f" '{file.stem}' {name_fault(file.stem)}; rename the file"
                             f" and its 'mod' line")
        module = Module(file.stem, [file])
        module.add_imports(header)
        found.append(module)
    for sub in folders:
        inner = sub / f"{sub.name}.cone"
        if not inner.is_file():
            raise CongoError(f"{sub}: a folder in gpu/ is a module folder, holding its"
                             f" designated file, {sub.name}.cone: gpu/ holds the package's"
                             f" GPU modules, and a folder with none would be part of no"
                             f" module")
        if name_fault(sub.name):
            raise CongoError(f"{inner}: a module folder names its module:"
                             f" '{sub.name}' {name_fault(sub.name)}; rename the folder,"
                             f" its designated file and its 'mod' line")
        found.append(scan_folder_module(sub.name, sub, inner))
    in_src = list(tree.children)
    for module in found:
        clash = next((m for m in in_src if m.name == module.name), None)
        if clash is not None:
            raise CongoError(f"{module.files[0]}: {pkg.name} has two submodules named"
                             f" '{module.name}', this one in gpu/ and {clash.files[0]} in"
                             f" src/; rename one")
        for inner_module, _ in module.walk():
            inner_module.gpu = True
        tree.children.append(module)
    tree.children.sort(key=lambda m: m.name)


# ---------------------------------------------------------------------------
# The registries, and the order packages are built in
# ---------------------------------------------------------------------------

def congo_home() -> Path:
    home = os.environ.get("CONGO_HOME")
    return Path(home) if home else Path.home() / ".congo"


def config_path() -> Path:
    return congo_home() / "config.toml"


def registry_folders() -> list[Path]:
    """The package folders searched, in order: the Cone repository's packages/
    first, then each folder the machine config lists.

    The machine config is <Congo home>/config.toml, the home being CONGO_HOME or
    ~/.congo:

        [registry]
        folders = ["D:/cone/mypackages", "~/cone/vendor"]
        indexes = ["https://example.com/team/registry.git"]

    A relative folder is relative to the config file's own folder. The indexes
    are registries of the other kind (see "Index registries" below), searched
    after every folder."""
    folders = [REPO_PACKAGES] if REPO_PACKAGES.is_dir() else []
    config = config_path()
    listed = registry_table().get("folders", [])
    if not isinstance(listed, list) or not all(isinstance(f, str) for f in listed):
        raise CongoError(f"{config}: [registry] folders must be a list of folder paths")
    for entry in listed:
        folder = Path(os.path.expandvars(os.path.expanduser(entry)))
        if not folder.is_absolute():
            folder = config.parent / folder
        folders.append(folder.resolve())
    return folders


def machine_config() -> dict:
    """The machine config, <Congo home>/config.toml, read; {} where there is none."""
    config = config_path()
    if not config.is_file():
        return {}
    try:
        return tomllib.loads(config.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, tomllib.TOMLDecodeError) as exc:
        raise CongoError(f"{config}: cannot read the machine config: {exc}") from None


def registry_table() -> dict:
    """The machine config's [registry] table; {} where there is none."""
    table = machine_config().get("registry", {})
    if not isinstance(table, dict):
        raise CongoError(f"{config_path()}: [registry] must be a table, with folders and indexes")
    return table


def registry_indexes() -> list[str]:
    """The index registries the machine config lists, in order: the git URLs (or
    folders) of repositories holding one TOML file per package."""
    listed = registry_table().get("indexes", [])
    if not isinstance(listed, list) or not all(isinstance(f, str) and f for f in listed):
        raise CongoError(f"{config_path()}: [registry] indexes must be a list of git URLs")
    return listed


# ---------------------------------------------------------------------------
# Index registries: a package fetched by name [Jon 23 Sep, hole 9]
# ---------------------------------------------------------------------------
#
# An index is a git repository holding one file per package, <name>.toml:
#
#     name = "core"
#     git = "https://github.com/jondgoodwin/cone.git"
#     commit = "0123456789abcdef0123456789abcdef01234567"
#     path = "packages/core"
#
# name is the package's flat name, git the repository its source is in, commit
# the one commit that is fetched (a push to that repository changes nothing a
# build gets; 'congo publish' moves the commit), and path, optional, the folder
# of the package in that repository (its root where it is left out), since the
# Cone repository holds many packages. A name no registry folder holds is looked
# up in the indexes, in the order listed; the repository is fetched at its
# commit into <Congo home>/src/ and the package built from there. Congo needs
# git on PATH for this and uses the credentials git has for the URL, which is how
# an index can be a private repository.

INDEX_KEYS = ("name", "git", "commit", "path")
COMMIT_RE = re.compile(r"(?:[0-9a-f]{40}|[0-9a-f]{64})\Z")


def git(*args: str, cwd: Path | None = None) -> subprocess.CompletedProcess:
    """git, its output captured. It never asks for a password on a terminal: with
    no credentials for a URL, git fails and Congo says so."""
    env = dict(os.environ, GIT_TERMINAL_PROMPT="0", LC_ALL="C")
    try:
        return subprocess.run(["git", *args], cwd=cwd, env=env, capture_output=True,
                              text=True, encoding="utf-8", errors="replace",
                              stdin=subprocess.DEVNULL)
    except FileNotFoundError:
        raise CongoError("git was not found on PATH; Congo uses it to fetch packages from"
                         " a registry") from None


def git_ok(*args: str, cwd: Path | None = None, doing: str) -> str:
    """git's output, or a CongoError saying what was being done and why git refused."""
    run = git(*args, cwd=cwd)
    if run.returncode != 0:
        why = run.stderr.strip() or run.stdout.strip() or f"exit status {run.returncode}"
        raise CongoError(f"{doing}: {why}")
    return run.stdout.strip()


def url_slug(url: str) -> str:
    """A folder name for a repository: its last name, and the first ten hex digits of
    the SHA-1 of its URL as written, which both Congos compute."""
    last = re.split(r"[/\\:]", url.rstrip("/\\"))[-1]
    last = re.sub(r"\.git\Z", "", last)
    last = re.sub(r"[^A-Za-z0-9._-]+", "_", last) or "repo"
    return f"{last}-{hashlib.sha1(url.encode('utf-8')).hexdigest()[:10]}"


def toml_string(text: str) -> str:
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def index_entry_text(name: str, git_url: str, commit: str, path: str) -> str:
    """The text of an index file, as 'congo publish' and tools/registry/make_index.py
    both write it (LF line ends, on every system)."""
    lines = [f"name = {toml_string(name)}", f"git = {toml_string(git_url)}",
             f"commit = {toml_string(commit)}"]
    if path:
        lines.append(f"path = {toml_string(path)}")
    return "\n".join(lines) + "\n"


@dataclass
class IndexEntry:
    name: str
    git: str
    commit: str
    path: str


class Index:
    """One index registry, cloned into <Congo home>/registry/ and brought up to date
    once in a run, the first time a name is looked up in it. Offline, the clone
    that is there is used, with a warning."""

    def __init__(self, url: str):
        self.url = url
        self.dir = congo_home() / "registry" / url_slug(url)
        self.refreshed = False

    def refresh(self) -> None:
        if self.refreshed:
            return
        self.refreshed = True
        if (self.dir / ".git").exists():
            run = git("fetch", "--quiet", "--depth", "1", "origin", cwd=self.dir)
            if run.returncode != 0:
                print(f"warning: cannot update the registry {self.url}, so the copy fetched"
                      f" before is used: {run.stderr.strip()}", file=sys.stderr)
            elif git("rev-parse", "--verify", "--quiet", "FETCH_HEAD", cwd=self.dir).returncode == 0:
                git_ok("reset", "--quiet", "--hard", "FETCH_HEAD", cwd=self.dir,
                       doing=f"cannot update the registry {self.url}")
            return
        say("Updating", f"registry {self.url}")
        self.dir.parent.mkdir(parents=True, exist_ok=True)
        git_ok("clone", "--quiet", "--depth", "1", self.url, str(self.dir),
               doing=f"cannot fetch the registry {self.url}")

    def entry(self, name: str) -> IndexEntry | None:
        """The index's entry for a package, or None. An unusable file is an error."""
        self.refresh()
        file = self.dir / f"{name}.toml"
        if not file.is_file():
            return None
        where = f"{self.url}: {name}.toml"
        try:
            data = tomllib.loads(file.read_text(encoding="utf-8"))
        except (OSError, UnicodeDecodeError, tomllib.TOMLDecodeError) as exc:
            raise CongoError(f"{where}: cannot read the entry: {exc}") from None
        for key in data:
            if key not in INDEX_KEYS:
                raise CongoError(f"{where}: '{key}' is not an index key; the keys are"
                                 f" {', '.join(INDEX_KEYS)}")
        for key in ("name", "git", "commit"):
            if not isinstance(data.get(key), str) or not data[key]:
                raise CongoError(f"{where}: needs {key}, a string")
        path = data.get("path", "")
        if not isinstance(path, str):
            raise CongoError(f"{where}: path must be a string")
        if data["name"] != name:
            raise CongoError(f"{where}: names the package '{data['name']}'")
        if not COMMIT_RE.match(data["commit"]):
            raise CongoError(f"{where}: commit must be a full commit hash: 40 (or 64) lower-case"
                             f" hex digits, which no later push can change")
        if data["git"].startswith("-") or "::" in data["git"]:
            raise CongoError(f"{where}: git must be a repository's URL or a folder, not an option"
                             f" or a transport helper")
        parts = [p for p in re.split(r"[/\\]", path) if p]
        if path.startswith(("/", "\\")) or ":" in path or ".." in parts or "." in parts:
            raise CongoError(f"{where}: path must be a folder inside the repository, written"
                             f" with '/' and no '..'")
        return IndexEntry(name, data["git"], data["commit"], "/".join(parts))


def remove_tree(folder: Path) -> None:
    """Delete a folder, read-only files (git's, which Windows will not delete) and
    read-only folders (whose entries only root may delete elsewhere) included."""
    def writable_then_remove(func, path, _exc):
        os.chmod(path, 0o700)
        func(path)
    if not IS_WINDOWS and folder.is_dir() and not folder.is_symlink():
        os.chmod(folder, 0o700)
        for root, folders, _ in os.walk(folder):      # top down: a folder is opened up before it is read
            for name in folders:
                inner = os.path.join(root, name)
                if not os.path.islink(inner):
                    os.chmod(inner, 0o700)
    shutil.rmtree(folder, onerror=writable_then_remove)


def checkout_source(entry: IndexEntry) -> Path:
    """The repository of an entry at its commit, under <Congo home>/src/, fetched
    there if it is not already; the folder of the package in it. Packages of one
    repository at one commit share the checkout."""
    clone = congo_home() / "src" / url_slug(entry.git) / entry.commit
    package = clone / entry.path if entry.path else clone
    if (clone / ".git").exists() and git("rev-parse", "HEAD", cwd=clone).stdout.strip() == entry.commit:
        return package
    doing = f"cannot fetch {entry.name} from {entry.git} at {entry.commit}"
    say("Downloading", f"{entry.name} ({entry.git} at {entry.commit[:10]})")
    partial = clone.with_name(entry.commit + ".partial")
    for old in (partial, clone):
        if old.exists():
            remove_tree(old)
    partial.mkdir(parents=True)
    git_ok("init", "--quiet", cwd=partial, doing=doing)
    git_ok("remote", "add", "origin", entry.git, cwd=partial, doing=doing)
    # The commit alone where the server allows it (GitHub does), else everything
    if git("fetch", "--quiet", "--depth", "1", "origin", entry.commit, cwd=partial).returncode != 0:
        git_ok("fetch", "--quiet", "origin", cwd=partial, doing=doing)
    git_ok("-c", "advice.detachedHead=false", "checkout", "--quiet", entry.commit,
           cwd=partial, doing=f"{doing} (is the commit in that repository?)")
    if git_ok("rev-parse", "HEAD", cwd=partial, doing=doing) != entry.commit:
        raise CongoError(f"{doing}: the checkout is not that commit")
    partial.rename(clone)
    return package


class Registry:
    """Package name -> its folder, answered from the registry folders in order.
    A package folder is a folder whose subfolders are packages, each found by its
    congo.toml and named by it, not by the subfolder. The indexes, searched after
    the folders, are used only by 'fetch', which 'restore' calls for a name no
    folder holds."""

    def __init__(self, folders: list[Path], indexes: list[str] = ()):
        self.folders = folders
        self.indexes = [Index(url) for url in indexes]
        self.missed: set[str] = set()
        self.packages: dict[str, Package] = {}
        for folder in folders:
            if not folder.is_dir():
                print(f"warning: registry folder {folder} does not exist", file=sys.stderr)
                continue
            for sub in sorted(folder.iterdir(), key=lambda p: p.name):
                manifest = sub / MANIFEST
                if not manifest.is_file():
                    continue
                try:
                    pkg = read_manifest(manifest)
                except CongoError as exc:
                    print(f"warning: skipped: {exc}", file=sys.stderr)
                    continue
                self.packages.setdefault(pkg.name, pkg)

    def find(self, name: str) -> Package | None:
        return self.packages.get(name)

    def fetch(self, name: str) -> Package | None:
        """The package of that name from the first index that has it, fetched and
        added to the registry; None where no index has it."""
        if name in self.missed or not NAME_RE.match(name):
            return None
        for index in self.indexes:
            entry = index.entry(name)
            if entry is None:
                continue
            folder = checkout_source(entry)
            manifest = folder / MANIFEST
            where = f"{index.url}: {name}.toml"
            if not manifest.is_file():
                raise CongoError(f"{where}: {entry.git} at {entry.commit[:10]} has no"
                                 f" {MANIFEST} in '{entry.path or '.'}'")
            pkg = read_manifest(manifest)
            if pkg.name != name:
                raise CongoError(f"{where}: the package at {entry.git} '{entry.path or '.'}'"
                                 f" is named '{pkg.name}', not '{name}'")
            self.packages[name] = pkg
            return pkg
        self.missed.add(name)
        return None

    def searched(self) -> str:
        where = [str(f) for f in self.folders] + [i.url for i in self.indexes]
        return ", ".join(where) or "(no registry folders)"


def restore(top: Package, registry: Registry) -> None:
    """The step before a build: every package the build imports that no registry
    folder holds is fetched from the indexes, and so are the packages it imports in
    turn. Nothing happens where no index is configured. The build then resolves
    every import through the registry as it always did [Jon 23 Sep, hole 12:
    restore and build stay separate steps]."""
    if not registry.indexes:
        return
    if registry.find(PRELUDE) is None:
        registry.fetch(PRELUDE)
    seen: set[str] = set()

    def visit(pkg: Package) -> None:
        if pkg.name in seen:
            return
        seen.add(pkg.name)
        for module, parent in scan_package(pkg).walk():
            sisters = {m.name for m in parent.children} if parent else set()
            for imp in module.imports:
                if imp.name is None or imp.name in sisters or imp.name == PRELUDE:
                    continue
                found = registry.find(imp.name) or registry.fetch(imp.name)
                if found is not None:
                    visit(found)

    visit(top)
    core = registry.find(PRELUDE)
    if core is not None:
        visit(core)


def open_registry() -> Registry:
    return Registry(registry_folders(), registry_indexes())


@dataclass
class Unit:
    """One package of the build, scanned, with what its modules import resolved."""
    pkg: Package
    tree: Module
    deps: dict[str, Package]                          # other packages, first-seen order
    lines: dict[int, dict[str, Package]]              # id(module) -> import name -> package
    kernels: bool = False     # what is compiled for the GPU holds compute entry points
    # The packages its gpu/ folder imports, first-seen order; None where it has no gpu/
    gpu_deps: dict[str, Package] | None = None


def include_for(pkg: Package, out: Path) -> Path:
    """What an importer of pkg is compiled against: the include file pkg's own
    compile generated, <name>.cone in the build folder, beside its object. Every
    package of a build is compiled into that one folder, each before what imports
    it, so the file is there, and current, when an importer's compile reads it.

    That holds for core, the prelude, whose include file the description names
    in a package line that conec loads the prelude from; and for a C PACKAGE,
    whose source is a C-named module ('mod @c ...') declaring what a C library
    defines: its generated include file is that source with a banner, and one
    rule for every package is simpler than an exception that saves nothing."""
    return out / f"{pkg.name}.cone"


def resolve_imports(pkg: Package, tree: Module, registry: Registry) -> Unit:
    """Which of each module's imports name another package. A submodule's import
    of a sister is answered inside the package, and one of a name of its parent
    too: those get no line. An import of 'core' names the prelude, which the
    compiler loads from the same include file its package line names."""
    deps: dict[str, Package] = {}
    lines: dict[int, dict[str, Package]] = {}
    for module, parent in tree.walk():
        mine = lines.setdefault(id(module), {})
        sisters = {m.name: m for m in parent.children} if parent else {}
        # A module of gpu/ is compiled for the GPU without src/, so it may not
        # use src/: not a sister there, and not a name of the root [Jon 3 Oct]
        from_gpu = module.gpu and parent is not None and not parent.gpu
        if from_gpu and module.extends is not None:
            sister = sisters.get(module.extends.name)
            if sister is not None and not sister.gpu:
                raise gpu_uses_src(pkg, module.extends, "extends", sister)
        for imp in module.imports:
            if imp.name is None:
                raise CongoError(f"{imp.where()}: import {imp.written}: a Congo build"
                                 f" imports a package by its name, not by a path")
            if imp.name in sisters:
                if from_gpu and not sisters[imp.name].gpu:
                    raise gpu_uses_src(pkg, imp, "import", sisters[imp.name])
                continue
            if from_gpu and imp.name != PRELUDE and registry.find(imp.name) is None:
                raise gpu_uses_src(pkg, imp, "import", None)
            if imp.name == PRELUDE:
                # The prelude is loaded already; an explicit import of it names
                # the very file it was loaded from, so the two are one module
                core = registry.find(PRELUDE)
                if core is not None and pkg.name != PRELUDE:
                    mine[imp.name] = core
                continue
            found = registry.find(imp.name)
            if found is None:
                if parent is not None:
                    continue      # a name of the parent, which the compiler resolves
                raise CongoError(f"{imp.where()}: import {imp.name}: no package named"
                                 f" '{imp.name}' in the registries searched:"
                                 f" {registry.searched()}")
            deps.setdefault(found.name, found)
            mine[imp.name] = found
    check_module_loops(pkg, tree, registry)
    # Only what is compiled for the GPU has its kernels built, so only its
    # source is read past the headers: a marked package's, or its gpu/ folder's
    kernels = any(holds_kernel(file) for module, _ in tree.walk()
                  if pkg.gpu or module.gpu for file in module.files)
    gpu_deps = None
    if any(module.gpu for module, _ in tree.walk()):
        gpu_deps = {}
        for module, _ in tree.walk():
            if module.gpu:
                for dep in lines[id(module)].values():
                    if dep.name != PRELUDE:
                        gpu_deps.setdefault(dep.name, dep)
    return Unit(pkg, tree, deps, lines, kernels, gpu_deps)


def gpu_uses_src(pkg: Package, imp: Import, verb: str, sister: Module | None) -> CongoError:
    """The refusal of a gpu/ module's import or extends of src/: a sister
    there, or a name of the root module, whose designated file is in src/."""
    what = (f"{sister.name} is a module of {pkg.name}'s src/ ({shown(sister.files[0])})"
            if sister is not None else
            f"{imp.name} is no package, so it would be a name of {pkg.name}'s root module,"
            f" in src/")
    return CongoError(f"{imp.where()}: {verb} {imp.name}: {what}, and gpu/ may not use src/:"
                      f" gpu/ is compiled for the GPU without src/. Move what both need into"
                      f" gpu/, which src/ may use")


def check_module_loops(pkg: Package, tree: Module, registry: Registry) -> None:
    """Imports are a DAG between the modules of a package too [Jon 23 Sep]. A
    module depends on each sister it imports or extends, on its parent where it
    imports a name of the parent, and on each of its own submodules: so a child
    that imports a name of its parent closes a loop of two. A loop is refused,
    naming it, as the compiler would refuse it (ErrorImportLoop); the compiler's
    own check is the backstop for a direct conec run."""
    parents: dict[int, Module | None] = {id(m): p for m, p in tree.walk()}

    def qualified(module: Module) -> str:
        parent = parents[id(module)]
        return f"{qualified(parent)}.{module.name}" if parent else module.name

    def edges(module: Module):
        """(kind, module depended on, the Import that wrote it or None)."""
        parent = parents[id(module)]
        sisters = {m.name: m for m in parent.children} if parent else {}
        if module.extends is not None and module.extends.name in sisters:
            yield "extends", sisters[module.extends.name], module.extends
        for imp in module.imports:
            if imp.name is None or imp.name == PRELUDE:
                continue
            if imp.name in sisters:
                yield "imports", sisters[imp.name], imp
            elif registry.find(imp.name) is None and parent is not None:
                yield "imports-name", parent, imp
        for child in module.children:
            yield "contains", child, None

    state: dict[int, str] = {}
    path: list[tuple[Module, str, Module, Import | None]] = []

    def step_text(frm: Module, kind: str, to: Module, imp: Import | None) -> str:
        if kind == "contains":
            return f"{qualified(frm)} contains {qualified(to)}"
        verb = {"imports": "imports", "extends": "extends"}.get(kind, f"imports {imp.name} of")
        return f"{qualified(frm)} {verb} {qualified(to)} at {imp.where()}"

    def visit(module: Module) -> None:
        state[id(module)] = "visiting"
        for kind, to, imp in edges(module):
            path.append((module, kind, to, imp))
            if state.get(id(to)) == "visiting":
                at = next(i for i, (m, *_) in enumerate(path) if m is to)
                loop = path[at:]
                chain = " -> ".join([qualified(m) for m, *_ in loop] + [qualified(to)])
                steps = "; ".join(step_text(*s) for s in loop)
                hint = (" A module may not depend on a module that contains it: move what"
                        " they share into a sister both import."
                        if any(k == "contains" for _, k, _, _ in loop) else "")
                raise CongoError(f"import loop between modules of package {pkg.name}:"
                                 f" {chain}. Imports between modules must not loop"
                                 f" ({steps}).{hint}")
            if state.get(id(to)) is None:
                visit(to)
            path.pop()
        state[id(module)] = "done"

    visit(tree)


def first_import(unit: Unit, name: str, gpu_only: bool = False) -> Import:
    """The first import of name in the package, in walk order; of its gpu/
    folder only, where asked."""
    for module, _ in unit.tree.walk():
        if gpu_only and not module.gpu:
            continue
        for imp in module.imports:
            if imp.name == name:
                return imp
    raise AssertionError(name)


def build_order(top: Package, registry: Registry) -> list[Unit]:
    """Every package the build needs, each after what it imports. Imports are a
    DAG between packages [Jon 23 Sep]: a loop is refused, naming it. The prelude,
    core, comes first of all, since every package uses it -- after the packages
    core itself imports (libc), which are C packages, given no prelude by the
    compiler, and so built before it. A package core imports, built on its own,
    needs no core at all."""
    order: list[Unit] = []
    state: dict[str, str] = {}
    units: dict[str, Unit] = {}
    stack: list[Unit] = []

    def visit(pkg: Package) -> None:
        state[pkg.key] = "visiting"
        unit = resolve_imports(pkg, scan_package(pkg), registry)
        units[pkg.key] = unit
        stack.append(unit)
        for name, dep in unit.deps.items():
            if state.get(name) == "visiting":
                at = next(i for i, u in enumerate(stack) if u.pkg.key == name)
                loop = stack[at:]
                chain = " -> ".join([u.pkg.name for u in loop] + [name])
                steps = "; ".join(
                    f"{u.pkg.name} imports {nxt} at {first_import(u, nxt).where()}"
                    for u, nxt in zip(loop, [u.pkg.name for u in loop[1:]] + [name]))
                raise CongoError(f"import loop between packages: {chain}. Imports between"
                                 f" packages must not loop ({steps}).")
            if state.get(name) is None:
                visit(dep)
        stack.pop()
        state[pkg.key] = "done"
        order.append(unit)

    if top.name != PRELUDE:
        core = registry.find(PRELUDE)
        if core is None:
            raise CongoError(f"no package named '{PRELUDE}', the prelude, in the"
                             f" registries searched: {registry.searched()}")
        visit(core)
        if top.key in state:
            # One of core's own imports: built with what it imports, and no core
            order.clear()
            state.clear()
    visit(top)
    return order


def prelude_needs(units: dict[str, Unit]) -> set[str]:
    """The packages core imports, directly or not: the C packages the prelude
    rests on (libc). Each is built before core and gets no prelude, so its
    description has no package line for core, whose include file does not exist
    yet when it is compiled."""
    needs: set[str] = set()

    def visit(name: str) -> None:
        for dep in units[name].deps:
            if dep not in needs:
                needs.add(dep)
                visit(dep)

    if PRELUDE in units:
        visit(PRELUDE)
    return needs


# ---------------------------------------------------------------------------
# The build description
# ---------------------------------------------------------------------------

def cone_path(path: Path) -> str:
    """A path as a build description writes it: absolute, with '/', since the
    description is read as Cone source and a backslash begins an escape."""
    return str(path.resolve()).replace("\\", "/").replace('"', '\\"')


def closure(unit: Unit, units: dict[str, Unit], registry_core: Package | None) -> list[Package]:
    """Every package in the unit's dependency closure, direct or indirect, in
    build order (each after what it imports), the prelude first, after what the
    prelude itself imports. These are the description's PACKAGE LINES: an include
    file is a module file like any other and may import [Jon 25 Sep], and what
    its imports reach is found there -- so core's include file's import of libc
    is answered by libc's line, in every description that has core's. The
    prelude's line is also where conec loads the prelude from. A package core
    imports gets neither: it is built before core, and has no prelude."""
    seen: dict[str, Package] = {}

    def visit(pkg: Package) -> None:
        for name, dep in units[pkg.key].deps.items():
            if name not in seen:
                visit(dep)
                seen[name] = dep

    if (registry_core is not None and unit.pkg.name != PRELUDE
            and PRELUDE in units and unit.pkg.key not in prelude_needs(units)):
        visit(registry_core)
        seen[PRELUDE] = registry_core
    visit(unit.pkg)
    return list(seen.values())


def description(unit: Unit, mode: str, output: str, out: Path,
                packages: list[Package] = (),
                homes: "Callable[[Package], Path] | None" = None) -> str:
    """The build description of one package; 'out' is the folder the include
    files of the packages it imports are in, or where 'homes' gives, for a
    package, the folder its own is in (the libraries a folder of packages
    shares, Session.home)."""
    def at(dep: Package) -> Path:
        return homes(dep) if homes is not None else out

    pkg = unit.pkg
    lines = [
        f"// The build description of {pkg.label()}, written by Congo for conec;",
        "// rewritten on every build, so edit the source, not this.",
        "",
        f"build: {mode}",
        f"output: {output}",
        "",
    ]
    # The package lines: where each package of the closure is found, for an
    # include file's own imports and, for core, for the prelude. Each is the
    # include file that package's compile generated into 'out'. The package's
    # own modules import only what their own lines, below, give them
    for dep in packages:
        lines.append(f'import {dep.name}: "{cone_path(include_for(dep, at(dep)))}"')
    if packages:
        lines.append("")

    def emit(module: Module, depth: int) -> None:
        pad = "    " * depth
        lines.append(f"{pad}{module.name}: {{")
        for file in module.files:
            lines.append(f'{pad}    "{cone_path(file)}"')
        for name, dep in unit.lines.get(id(module), {}).items():
            lines.append(f'{pad}    import {name}: "{cone_path(include_for(dep, at(dep)))}"')
        for child in module.children:
            emit(child, depth + 1)
        lines.append(f"{pad}}}")

    emit(unit.tree, 0)
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------------------
# The compiler, conestd and the linker
# ---------------------------------------------------------------------------

def find_conec() -> Path:
    """CONEC names the compiler; else the Cone repository's own build,
    build/x64-release/conec.exe (build/arm64-release/conec on macOS); else 'conec' on PATH."""
    named = os.environ.get("CONEC")
    if named:
        path = Path(named)
        if not path.is_file():
            raise CongoError(f"CONEC names {path}, which does not exist")
        return path
    if REPO_CONEC.is_file():
        warn_if_stale(REPO_CONEC)
        return REPO_CONEC
    on_path = shutil.which("conec")
    if on_path:
        return Path(on_path)
    raise CongoError(f"no conec: set CONEC to the compiler, build it at {REPO_CONEC},"
                     " or put conec on PATH")


def warn_if_stale(conec: Path) -> None:
    """A stale conec fails good sources in ways that look like a language
    regression. The repository's build is checked against its sources, as the
    test runner checks it."""
    stamp = conec.stat().st_mtime
    sources = REPO / "compiler" / "c"
    for path in sources.rglob("*"):
        if path.suffix in (".c", ".h") and path.stat().st_mtime > stamp:
            print(f"warning: {conec} is older than {path.relative_to(REPO)}; rebuild it"
                  f" (python test/run.py --build) before trusting what it reports",
                  file=sys.stderr)
            return


def conestd_path(conec: Path) -> Path:
    """Where conestd is: the one CONESTD names, else the one built beside conec,
    whether or not it is there."""
    named = os.environ.get("CONESTD")
    return Path(named) if named else conec.parent / ("conestd.lib" if IS_WINDOWS
                                                     else "libconestd.a")


def find_conestd(conec: Path) -> Path:
    """CONESTD names the runtime library; else it is the one built beside conec."""
    path = conestd_path(conec)
    if not path.is_file():
        raise CongoError(f"no conestd library at {path}; build it with conec, or set"
                         f" CONESTD")
    return path


# cnmalloc is every Windows program's allocator (row 1459): cn.lib, built once per conec
# build beside conestd, goes at the end of the link line, where _LINK_ would put it.
# --no-cnmalloc, [build] cnmalloc = false and [build] nocnmalloc = [tests] turn it off.
CNMALLOC = [True]
_CN_LOCK = threading.Lock()
_CN_STATE: dict[str, Path] = {}
_CN_SAID: set[str] = set()


def say_once(key: str, text: str) -> None:
    if key not in _CN_SAID:
        _CN_SAID.add(key)
        print(text, file=sys.stderr, flush=True)


def cnmalloc_sources() -> list[Path]:
    pkg = REPO / "packages" / "cnmalloc"
    found = [p for folder, pattern in ((pkg / "src", "*.cone"), (pkg / "shim", "*"))
             for p in folder.glob(pattern) if p.is_file()]
    return found + [pkg / "congo.toml"]


def cnmalloc_lib(conec: Path) -> Path | None:
    """cn.lib, built (by packages/cnmalloc/shim/build-cn.ps1) the first time it is wanted after
    conec, conestd or cnmalloc changed, and kept in a folder beside conestd; None when it cannot
    be had (no shim sources: an installed Congo), said once. Processes serialise on a lock
    folder, so a parallel package run builds it once."""
    script = REPO / "packages" / "cnmalloc" / "shim" / "build-cn.ps1"
    if not script.is_file():
        say_once("nosrc", "congo: warning: cnmalloc's shim sources are not here; programs link the"
                          " C runtime's heap")
        return None
    folder = conestd_path(conec).parent / "cnmalloc"
    lib = folder / "cn.lib"
    # What cn.lib was built from: path, size and mtime of each input, kept beside it. Fresh means the
    # stamp matches. File times are never compared with cn.lib's own: an install's files are dated by
    # the zip, which can be hours ahead of the clock, and a comparison then rebuilt forever.
    stamp_file = folder / "cn.stamp"
    inputs = sorted((*cnmalloc_sources(), conec, conestd_path(conec)), key=str)
    want = "".join(f"{t}\t{t.stat().st_size}\t{t.stat().st_mtime_ns}\n" for t in inputs if t.is_file())

    def fresh() -> bool:
        try:
            return lib.is_file() and stamp_file.read_text(encoding="utf-8") == want
        except OSError:
            return False

    with _CN_LOCK:
        if "lib" in _CN_STATE and fresh():
            return _CN_STATE["lib"]
        folder.mkdir(parents=True, exist_ok=True)
        lock = folder / "build.lock"
        while not fresh():
            try:
                lock.mkdir()
            except FileExistsError:
                # another process is building it; a lock older than 20 minutes is dead
                try:
                    if time.time() - lock.stat().st_mtime > 1200:
                        lock.rmdir()
                        continue
                except OSError:
                    pass
                time.sleep(1.0)
                continue
            try:
                if fresh():
                    break
                say("Building", f"cn.lib (cnmalloc) in {shown(folder)}")
                out = folder / f"out-{os.getpid()}"
                shell = shutil.which("pwsh") or shutil.which("powershell") or os.path.join(
                    os.environ.get("SystemRoot", r"C:\Windows"), "System32", "WindowsPowerShell", "v1.0", "powershell.exe")
                env = dict(os.environ)
                env["CONEC"] = str(conec)
                env["CONESTD"] = str(conestd_path(conec))
                env["CONGO_PYTHON"] = sys.executable  # build-cn.ps1 runs congo with it: an install has no python on its PATH
                result = subprocess.run(
                    [shell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script),
                     "-Out", str(out)], env=env, capture_output=True)
                if result.returncode != 0 or not (out / "cn.lib").is_file():
                    raise CongoError("building cn.lib (cnmalloc/shim/build-cn.ps1) failed; build"
                                     " with --no-cnmalloc to skip it:\n"
                                     + console_text(result.stdout) + console_text(result.stderr))
                os.replace(out / "cn.lib", lib)
                stamp_file.write_text(want, encoding="utf-8")
                shutil.rmtree(out, ignore_errors=True)
                break                       # built once for this stamp: never twice in one call
            finally:
                try:
                    lock.rmdir()
                except OSError:
                    pass
        _CN_STATE["lib"] = lib
        return lib


def cnmalloc_wanted(pkg: Package | None, test: str | None = None) -> bool:
    """Whether a program of pkg (the test or example named 'test', if any) links cnmalloc."""
    if not IS_WINDOWS or not CNMALLOC[0]:
        return False
    if pkg is not None and (not pkg.cnmalloc or (test is not None and test in pkg.no_cnmalloc)):
        return False
    return True


def link_env_has_cnmalloc() -> bool:
    return any(Path(w.strip('"')).name.lower() in ("cn.lib", "cnd.lib")
               for w in shlex.split(os.environ.get("_LINK_", ""), posix=False))


def sanitize_cc(default: str) -> str:
    """The C compiler and linker driver of a sanitized build: CONGO_SANITIZE_CC,
    else clang-23 or clang (the sanitizer runtime has to be the one of the
    compiler that made the instrumented IR, as conec's is LLVM's), else 'default'."""
    return (os.environ.get("CONGO_SANITIZE_CC") or shutil.which("clang-23")
            or shutil.which("clang") or default)


_SANITIZED_CONESTD: dict[str, Path] = {}
_SANITIZED_CONESTD_LOCK = threading.Lock()


def sanitized_conestd(conec: Path, kind: str, cc: str) -> Path:
    """The instrumented conestd of a --sanitize=<kind> build, kept in its own
    folder beside the plain one (conestd-sanitize-<kind>/libconestd.a) so a plain
    build never links it. Its Cone module is compiled with conec --sanitize=<kind>,
    its C files with -fsanitize=<kind>; both are rebuilt when conec, the compiler
    driver or any conestd, core or libc source changed."""
    source = REPO / "packages" / "conestd"
    if not (source / "conestd.cone").is_file():
        raise CongoError(f"--sanitize needs conestd's sources at {source}")
    folder = conestd_path(conec).parent / f"conestd-sanitize-{kind}"
    lib = folder / "libconestd.a"
    with _SANITIZED_CONESTD_LOCK:
        if str(lib) in _SANITIZED_CONESTD:
            return lib
        inputs = sorted([*source.glob("*.cone"), *source.glob("*.c"), *source.glob("*.h"),
                         REPO / "packages" / "core" / "src" / "core.cone",
                         REPO / "packages" / "libc" / "src" / "libc.cone"])
        key = key_of([f"conec {tool_hash(conec)}", f"cc {cc}", f"kind {kind}",
                      *(f"{path.name} {content_hash(path)}" for path in inputs if path.is_file())])
        stamp = folder / "key.txt"
        if not (lib.is_file() and stamp.is_file() and stamp.read_text() == key):
            print(f"   Compiling conestd (sanitize={kind})")
            objs_dir = folder / "obj"
            shutil.rmtree(folder, ignore_errors=True)
            objs_dir.mkdir(parents=True)
            steps = [conec_command([str(conec), f"--output={objs_dir}", str(source / "conestd.cone")])]
            objs = [objs_dir / "conestd.o"]
            for c_file in sorted(source.glob("*.c")):
                obj = objs_dir / (c_file.stem + ".c.o")
                steps.append([cc, f"-fsanitize={kind}", "-g", "-O1", "-fPIC", "-fno-omit-frame-pointer",
                              "-c", str(c_file), "-o", str(obj)])
                objs.append(obj)
            steps.append(["ar", "rcs", str(lib), *map(str, objs)])
            for step in steps:
                result = subprocess.run(step, capture_output=True)
                if result.returncode != 0:
                    raise CongoError(f"building the sanitized conestd failed ({step[0]}):\n"
                                     + utf8_text(result.stdout + result.stderr))
            stamp.write_text(key)
        _SANITIZED_CONESTD[str(lib)] = lib
        return lib


def newlines(text: str) -> str:
    """Every line end made '\\n', as text=True's universal newlines make '\\r\\n'
    and a lone '\\r'."""
    return text.replace("\r\n", "\n").replace("\r", "\n")


def utf8_text(data: bytes) -> str:
    """What conec, or vswhere with -utf8, printed: UTF-8."""
    return newlines(data.decode("utf-8", "replace"))


def vcvars_timeout() -> int:
    """Seconds a run of vcvars64.bat may take: CONGO_VCVARS_TIMEOUT (a positive
    whole number), else 120. A hung run fails plainly instead of holding a lane."""
    raw = os.environ.get("CONGO_VCVARS_TIMEOUT", "").strip()
    return int(raw) if raw.isdigit() and int(raw) > 0 else 120


def console_text(data: bytes) -> str:
    """What a console program Congo starts printed, link.exe and cmd among
    them: text in the code page of the console it shares with Congo, or, when
    Congo has none, of the console Windows makes for it, whose code page is
    the OEM one. Read through Windows' own conversion, as the Cone Congo
    reads it."""
    if not IS_WINDOWS:
        return utf8_text(data)
    import ctypes
    kernel32 = ctypes.windll.kernel32
    page = kernel32.GetConsoleOutputCP() or kernel32.GetOEMCP()
    if page == 65001:
        return utf8_text(data)
    return newlines(codecs.code_page_decode(page, data, "replace", True)[0])


def find_vcvars() -> str | None:
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) \
        / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if vswhere.exists():
        result = subprocess.run(
            [str(vswhere), "-latest", "-products", "*",
             "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
             "-property", "installationPath", "-utf8"],
            capture_output=True)
        root = utf8_text(result.stdout).strip().splitlines()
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


BUILD_TOOLS_URL = "https://aka.ms/vs/17/release/vs_BuildTools.exe"
BUILD_TOOLS_ARGS = "--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"


def require_linker(find=None) -> None:
    """On Windows, stop before anything is compiled when there is no Microsoft
    linker to be had: the message names the Build Tools and where to get them,
    as Linux's 'no cc or gcc' does. `find` stands in for find_vcvars."""
    if not IS_WINDOWS:
        return
    inherited = shutil.which("link.exe")
    if inherited and is_msvc_linker(inherited):
        return
    if (find or find_vcvars)() is None:
        raise CongoError(
            "no linker: Congo links with Microsoft's C++ Build Tools, which are not installed.\n"
            "Download Microsoft's installer, " + BUILD_TOOLS_URL + ",\n"
            "and run it once from an administrator prompt with these arguments:\n"
            f"    {BUILD_TOOLS_ARGS}\n"
            "(where winget is present: winget install Microsoft.VisualStudio.2022.BuildTools"
            f" --override \"{BUILD_TOOLS_ARGS}\"). Then run congo again.")


def is_msvc_linker(tool: str) -> bool:
    """Git for Windows ships a coreutils link.exe, which is not a linker at all,
    so an inherited link.exe is trusted only when it says it is Microsoft's."""
    try:
        banner = subprocess.run([tool, "/?"], capture_output=True,
                                stdin=subprocess.DEVNULL, timeout=20)
    except (OSError, subprocess.SubprocessError):
        return False
    return "Microsoft" in console_text(banner.stdout) + console_text(banner.stderr)


def env_value(env: dict[str, str], name: str) -> str | None:
    """A variable by its name in any case, as Windows names it: os.environ spells
    WindowsSdkDir WINDOWSSDKDIR."""
    name = name.upper()
    return next((v for k, v in env.items() if k.upper() == name), None)


def with_set_output(base: dict[str, str], printed: str) -> dict[str, str]:
    """base with the variables cmd's set printed, one entry per variable in
    base's spelling of its name: a Command Prompt's own PATH is Path, which set
    prints, and os.environ, so base, spells it PATH."""
    env = dict(base)
    spelled = {k.upper(): k for k in env}
    for line in printed.splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            env[spelled.get(key.upper(), key)] = value
    return env


def msvc_target(tool: str, env: dict[str, str]) -> str | None:
    """The machine a Microsoft link.exe links for, lower-cased (x64, x86, arm64),
    or None when nothing says. Its folder says first, bin\\Host<host>\\<target>,
    since that is the linker that would run; else what VsDevCmd.bat and
    vcvars*.bat record, VSCMD_ARG_TGT_ARCH."""
    folder = Path(tool).parent
    if folder.parent.name.lower().startswith("host"):
        return folder.name.lower()
    target = env_value(env, "VSCMD_ARG_TGT_ARCH")
    return target.lower() if target else None


def without_vs_libs(env: dict[str, str]) -> dict[str, str]:
    """env with the folders a Visual Studio environment put on LIB taken out --
    each entry under the Visual Studio or Windows SDK folder the environment
    names -- and every other entry, the user's own, kept in order. vcvars64.bat
    puts its own folders in front of what LIB already lists, and an x86
    environment's left behind them would still be searched. (PATH keeps its
    x86 folders: vcvars64.bat's link.exe is found first.)"""
    roots = [os.path.normcase(os.path.normpath(root)) + os.sep
             for root in (env_value(env, k) for k in
                          ("VSINSTALLDIR", "WindowsSdkDir", "UniversalCRTSdkDir"))
             if root]

    def put_there(entry: str) -> bool:
        where = os.path.normcase(os.path.normpath(entry)) + os.sep
        return any(where.startswith(root) for root in roots)

    env = dict(env)
    for key in env:
        if key.upper() == "LIB":
            env[key] = os.pathsep.join(entry for entry in env[key].split(os.pathsep)
                                       if entry and not put_there(entry))
    return env


class MsvcEnvironment:
    """What vcvars64.bat does to an environment, captured once and kept in the
    Congo home, <Congo home>/msvc-env.json, so that a link needs no run of it:
    each run takes seconds, and every build folder's link needed one.

    The file holds, for each variable vcvars64.bat sets or changes, its value
    as a TEMPLATE in which <congo:base> stands for the variable's value before
    vcvars64.bat ran: so PATH, LIB and the rest keep whatever the environment
    Congo starts from lists (SDL3's lib folder on LIB, say) behind or around
    Visual Studio's, as a run of vcvars64.bat would. The list variables are
    given a marker for their value while it runs, so that where it puts the
    base is found even where there was none.

    The file is KEYED by vcvars64.bat's path and the content of the files that
    decide what it sets: vcvars64.bat, vcvarsall.bat, VsDevCmd.bat, the
    default tools version files beside vcvars64.bat, and the Windows SDK
    versions installed. A Visual Studio update changes the key, and the
    environment is captured again. One whose LIB names a folder that is gone,
    or in which no Microsoft link.exe is found, or with which a link fails
    the way a broken environment does (Linker.environmental), is captured
    again once. '--no-cache' captures it again too. Used only where Congo
    runs vcvars64.bat itself: an inherited x64 environment is used as it is,
    and an x86 Developer Command Prompt's is converted by a run, as before."""

    FILE = "msvc-env.json"
    FORMAT = 1
    BASE = "<congo:base>"
    # The lists vcvars64.bat adds its folders to; PATH is one too, and is
    # never empty
    LISTS = ("LIB", "LIBPATH", "INCLUDE", "EXTERNAL_INCLUDE")
    MARK = r"C:\congo-msvc-environment-base"

    @staticmethod
    def path() -> Path:
        return congo_home() / MsvcEnvironment.FILE

    @staticmethod
    def key(vcvars: str) -> str:
        build = Path(vcvars).parent                     # VC\Auxiliary\Build
        files = [Path(vcvars), build / "vcvarsall.bat",
                 *sorted(build.glob("Microsoft.VCToolsVersion*.txt")),
                 build.parents[2] / "Common7" / "Tools" / "VsDevCmd.bat"]
        lines = [f"format {MsvcEnvironment.FORMAT}", f"vcvars {os.path.normcase(vcvars)}"]
        lines += [f"{f.name} {content_hash(f) if f.is_file() else 'absent'}" for f in files]
        kits = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) \
            / "Windows Kits" / "10" / "Lib"
        sdks = sorted(p.name for p in kits.iterdir() if p.is_dir()) if kits.is_dir() else []
        lines.append("sdks " + " ".join(sdks))
        return hashlib.sha256("\n".join(lines).encode("utf-8")).hexdigest()

    @staticmethod
    def capture(base: dict[str, str], vcvars: str) -> tuple[dict[str, str], tuple[str, str]]:
        """Run vcvars64.bat over base: the templates of what it set, and the
        run (the batch file and what it printed)."""
        probe = dict(base)
        spelled = {k.upper(): k for k in probe}
        for name in MsvcEnvironment.LISTS:
            probe[spelled.get(name, name)] = MsvcEnvironment.MARK
        env, ran = Linker.run_vcvars(probe, vcvars)
        templates: dict[str, str] = {}
        for name, value in env.items():
            upper = name.upper()
            before = env_value(probe, name)
            # What a run keeps of the environment it started in, to undo it
            if upper.startswith("__VSCMD_PREINIT") or value == before:
                continue
            if upper in MsvcEnvironment.LISTS:
                value = value.replace(MsvcEnvironment.MARK, MsvcEnvironment.BASE)
            elif before:
                value = value.replace(before, MsvcEnvironment.BASE)
            templates[name] = value
        return templates, ran

    @staticmethod
    def apply(templates: dict[str, str], base: dict[str, str]) -> dict[str, str]:
        """base with what vcvars64.bat set: each template with base's own value
        in place of <congo:base>, an empty one taken out with its ';'."""
        env = dict(base)
        spelled = {k.upper(): k for k in env}
        mark = MsvcEnvironment.BASE
        for name, template in templates.items():
            now = env_value(base, name) or ""
            value = (template.replace(mark, now) if now else
                     template.replace(";" + mark, "").replace(mark + ";", "").replace(mark, ""))
            env[spelled.get(name.upper(), name)] = value
        return env

    @staticmethod
    def load(key: str) -> dict[str, str] | None:
        try:
            data = json.loads(MsvcEnvironment.path().read_text(encoding="utf-8"))
        except (OSError, UnicodeDecodeError, ValueError):
            return None
        templates = data.get("variables") if isinstance(data, dict) else None
        if (data.get("key") != key or not isinstance(templates, dict)
                or not all(isinstance(k, str) and isinstance(v, str)
                           for k, v in templates.items())):
            return None
        # A folder LIB names that is gone (an SDK removed): captured again
        lib = next((v for k, v in templates.items() if k.upper() == "LIB"), "")
        if not all(Path(entry).is_dir() for entry in lib.split(";")
                   if entry and entry != MsvcEnvironment.BASE):
            return None
        return templates

    @staticmethod
    def save(key: str, vcvars: str, templates: dict[str, str]) -> None:
        """Written whole or not at all; a home that cannot be written keeps
        nothing, and the next link runs vcvars64.bat again."""
        path = MsvcEnvironment.path()
        partial = path.with_name(f"{path.name}.{os.getpid()}.partial")
        try:
            path.parent.mkdir(parents=True, exist_ok=True)
            partial.write_text(json.dumps({"format": MsvcEnvironment.FORMAT, "key": key,
                                           "vcvars": vcvars, "variables": templates},
                                          indent=1, sort_keys=True), encoding="utf-8")
            os.replace(partial, path)
        except OSError:
            partial.unlink(missing_ok=True)

    @staticmethod
    def recorded_vcvars() -> str | None:
        """The vcvars64.bat the file was captured from, where it is still there:
        so that a link need not ask vswhere where Visual Studio is."""
        try:
            vcvars = json.loads(MsvcEnvironment.path().read_text(encoding="utf-8")).get("vcvars")
        except (OSError, UnicodeDecodeError, ValueError, AttributeError):
            return None
        return vcvars if isinstance(vcvars, str) and Path(vcvars).is_file() else None

    @staticmethod
    def environment(base: dict[str, str], fresh: bool = False
                    ) -> tuple[dict[str, str], tuple[str, str] | None, bool]:
        """vcvars64.bat's environment over base: (the environment, the run of
        vcvars64.bat where there was one, whether it came from the file).
        'fresh' captures it again whatever the file holds; so does
        CONE_VCVARS_NOCACHE=1 in the environment."""
        fresh = fresh or os.environ.get("CONE_VCVARS_NOCACHE") == "1"
        if not fresh:
            vcvars = MsvcEnvironment.recorded_vcvars()
            if vcvars is not None:
                key = MsvcEnvironment.key(vcvars)
                templates = MsvcEnvironment.load(key)
                if templates is not None:
                    return MsvcEnvironment.apply(templates, base), None, True
        vcvars = find_vcvars()
        if vcvars is None:
            raise CongoError("no Visual Studio C++ tools (vcvars64.bat) to link with")
        templates, ran = MsvcEnvironment.capture(base, vcvars)
        MsvcEnvironment.save(MsvcEnvironment.key(vcvars), vcvars, templates)
        return MsvcEnvironment.apply(templates, base), ran, False


class Linker:
    """The system linker, with the environment it needs. On Windows that is
    Microsoft's link.exe in the environment vcvars64.bat sets up, which Congo
    produces itself, so no Developer Command Prompt is needed. An inherited
    environment is used only when its link.exe is Microsoft's and links for x64,
    as conec's objects are: Visual Studio's default Developer Command Prompt
    links for x86."""

    def __init__(self, conestd: Path, base: dict[str, str] | None = None):
        """'base' is the environment Congo starts from, its own by default."""
        self.conestd = conestd
        self.base = dict(os.environ) if base is None else dict(base)
        self.env = dict(self.base)
        # Whether the environment came from the cache in the Congo home, and
        # whether it has been captured again since (MsvcEnvironment)
        self.cached = self.recaptured = False
        if IS_WINDOWS:
            ran: tuple[str, str] | None = None     # vcvars64.bat, and what it printed
            inherited = shutil.which("link.exe", path=env_value(self.base, "PATH") or "")
            if not (inherited and is_msvc_linker(inherited)):
                self.env, ran, self.cached = MsvcEnvironment.environment(
                    self.base, fresh=not USE_CACHE[0])
            elif msvc_target(inherited, self.env) not in (None, "x64"):
                # Silently, as when there is no linker: nothing is the user's to fix
                self.env, ran = self.run_vcvars(without_vs_libs(self.env))
            tool = self.find_tool()
            if tool is None and self.recapture():
                tool = self.find_tool()
            if tool is None:
                path = env_value(self.env, "PATH") or ""
                found = shutil.which("link.exe", path=path)
                raise CongoError(self.no_linker(found, path, ran or self.ran))
            self.tool = tool
        else:
            tool = shutil.which("cc") or shutil.which("gcc")
            if tool is None:
                raise CongoError("no cc or gcc on PATH to link with")
            self.tool = tool

    ran: tuple[str, str] | None = None      # the run of vcvars64.bat a recapture made

    def find_tool(self) -> str | None:
        """Microsoft's link.exe on the environment's PATH, or None."""
        tool = shutil.which("link.exe", path=env_value(self.env, "PATH") or "")
        return tool if tool is not None and is_msvc_linker(tool) else None

    def recapture(self) -> bool:
        """Where the environment came from the cache and has not been captured
        again yet, capture it again from vcvars64.bat, replacing the cache, and
        find link.exe in it; whether that was done. Once a Linker, so that an
        environment that is not the trouble costs one run of vcvars64.bat."""
        if not self.cached or self.recaptured:
            return False
        self.recaptured = True
        self.env, self.ran, _ = MsvcEnvironment.environment(self.base, fresh=True)
        tool = self.find_tool()
        if tool is not None:
            self.tool = tool
        return True

    def environmental(self, said: str, code: int | None, libraries: list[str]) -> bool:
        """Whether a failed link looks like the environment's fault rather than
        the build's: link.exe could not run, or ended with a status of
        Windows' own (a DLL of its own not found), or could not open a library
        that no package of the build names (the C runtime's, the Windows SDK's)."""
        if code is None or code & 0xFFFFFFFF >= 0xC0000000:
            return True
        named = {f"{lib}.lib".lower() for lib in libraries}
        for file in re.findall(r"cannot open (?:input )?file '([^']+)'", said):
            if file.lower().endswith(".lib") and Path(file).name.lower() not in named:
                return True
        return False

    @staticmethod
    def no_linker(tool: str | None, path: str, ran: tuple[str, str] | None) -> str:
        """Why no Microsoft link.exe was found: which vcvars64.bat ran and how its
        output ended, and the folders searched."""
        lines = ["no Microsoft link.exe: install Visual Studio's C++ tools"
                 " (Congo runs vcvars64.bat to find it)"]
        if tool is not None:
            lines.append(f"the link.exe found, {tool}, is not Microsoft's")
        if ran is not None:
            vcvars, printed = ran
            tail = printed.strip().splitlines()[-15:]
            lines.append(f"ran {vcvars}, which printed "
                         + ("nothing" if not tail else "(the end of it):"))
            lines += [f"    {line}" for line in tail]
        lines.append("searched for link.exe in PATH's folders:")
        lines += [f"    {folder}" for folder in path.split(os.pathsep) if folder]
        return "\n".join(lines)

    @staticmethod
    def vs_environment(base: dict[str, str] | None = None) -> dict[str, str]:
        """vcvars64.bat's environment, run in base (by default Congo's own). It
        keeps what LIB already lists, behind its own folders."""
        return Linker.run_vcvars(dict(os.environ) if base is None else base)[0]

    @staticmethod
    def run_vcvars(base: dict[str, str], vcvars: str | None = None
                   ) -> tuple[dict[str, str], tuple[str, str]]:
        """vcvars64.bat's environment, run in base, and the batch file with what
        it printed, which a failure to find link.exe shows."""
        vcvars = vcvars or find_vcvars()
        if vcvars is None:
            raise CongoError("no Visual Studio C++ tools (vcvars64.bat) to link with")
        # A single string, not a list: list2cmdline would escape the quotes
        # around the batch path, and cmd would not recognise it. The marker
        # divides what vcvars64.bat prints, in the console's code page, from
        # the environment, which 'cmd /u' prints in UTF-16 so that every value
        # arrives whole.
        marker = "--congo: vcvars64.bat's environment--"
        limit = vcvars_timeout()
        proc = subprocess.Popen(f'cmd /c ""{vcvars}" && echo {marker}&& cmd /u /c set"',
                                env=base, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            out, err_bytes = proc.communicate(timeout=limit)
        except subprocess.TimeoutExpired:
            # Our own child and what it started, by the id Popen gave
            subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
            try:
                proc.communicate(timeout=10)
            except subprocess.TimeoutExpired:
                pass
            raise CongoError(f"{vcvars} did not finish in {limit} s and was stopped "
                             "(CONGO_VCVARS_TIMEOUT sets the limit, in seconds)")
        result = subprocess.CompletedProcess(proc.args, proc.returncode, out, err_bytes)
        before, found, after = result.stdout.partition(marker.encode())
        printed = console_text(before)
        variables = ""
        if found:
            # After the line end echo writes
            after = after[2:] if after.startswith(b"\r\n") else after
            variables = newlines(after.decode("utf-16-le", "replace"))
        err = console_text(result.stderr)
        if result.returncode != 0 or not variables:
            raise CongoError(f"{vcvars} failed:\n{printed}{err}")
        return with_set_output(base, variables), (vcvars, printed + err)

    def command(self, objs: list[Path], exe: Path, libraries: list[str] = (),
                paths: list[Path] = (), release: bool = False,
                strip: bool = False, extra: list[str] = ()) -> list[str]:
        """The link line: the objects, conestd, then the C libraries the packages'
        [link] tables name, each searched for first in their [link] paths. A
        release link folds identical functions (/OPT:ICF), the net under the
        compiler's size gate on generic instances: the copies each object keeps
        for itself that came out the same are one again in the program, and
        drops what nothing reaches (/OPT:REF; `--gc-sections` on Linux and `-dead_strip` on macOS,
        which no debug link passes). On
        Windows a link that is not stripped, debug or release, also writes the debug info
        of the objects (CodeView) into a PDB beside the .exe, which a profiler
        reads for function names and lines; on Linux the info stays in the ELF.
        No Windows link is incremental (/INCREMENTAL:NO): Congo deletes the
        program before each link, so there is nothing to reuse, and the .ilk, the
        padding in the .exe and the larger PDB would only cost disk. link.exe
        reads _LINK_ after the line, so /INCREMENTAL there wins."""
        if IS_WINDOWS:
            # The C runtime's own libraries are the toolchain's and stay here;
            # the Windows SDK's import libraries a package calls (sync's
            # synchronization, process's shell32, iocore's ws2_32 and ntdll)
            # are named by that package's [link.windows]
            return [self.tool, "/NOLOGO", *map(str, objs), str(self.conestd),
                    *(f"/LIBPATH:{p}" for p in paths), *(f"{lib}.lib" for lib in libraries),
                    f"/OUT:{exe}", "/SUBSYSTEM:CONSOLE", "msvcrt.lib",
                    "legacy_stdio_definitions.lib", "/INCREMENTAL:NO",
                    *(["/OPT:REF,ICF"] if release else []),
                    *(["/DEBUG"] if not strip else []), *extra]
        # Linux only (cnmalloc, row 550): CONGO_LINK_EXTRA names files (objects, archives; split like a shell line) that go on
        # the link line after the program's objects, as Windows' _LINK_ does; a program that links cnmalloc's shim names
        # its object there. The shim is a plain object, never an archive member or a shared library (its names have to win
        # over the C library's, and its thread-locals are initial-exec). And the executable exports the shim's own names,
        # cnmalloc_*, to dlsym(RTLD_DEFAULT) (the actors runtime and conestd's heap region look them up), through
        # --dynamic-list: not --export-dynamic, which would export every symbol of every program. No program has such a
        # name unless it links the shim, so the list is harmless to the rest. Apple's linker has no --dynamic-list, and
        # cnmalloc is Linux's alone, so a macOS link names no list.
        extra = shlex.split(os.environ.get("CONGO_LINK_EXTRA", ""))
        exports = []
        if HOST_OS != "macos":
            dynamic = exe.with_name(exe.name + ".dynlist")
            dynamic.write_text("{\n  cnmalloc_*;\n};\n")
            exports = [f"-Wl,--dynamic-list={dynamic}"]
        # A release link drops the sections no live code reaches, as Windows' /OPT:REF does: the compiler gives every
        # symbol a section of its own for this. The symbols the dynamic list exports stay roots. Debug links are left alone.
        strip_unreached = (["-Wl,-dead_strip"] if HOST_OS == "macos" else ["-Wl,--gc-sections"]) if release else []
        # Homebrew's folder is not one Apple's linker looks in: a C library a package names (SDL3) is looked for there
        # after the packages' own paths
        if HOST_OS == "macos" and libraries and HOMEBREW_LIB.is_dir():
            paths = [*paths, HOMEBREW_LIB]
        driver = sanitize_cc(self.tool) if SANITIZE[0] else self.tool
        return [driver, *map(str, objs), *extra, str(self.conestd),
                *(f"-L{p}" for p in paths), *(f"-l{lib}" for lib in libraries),
                *([f"-fsanitize={SANITIZE[0]}"] if SANITIZE[0] else []),
                *exports, *strip_unreached,
                "-o", str(exe), "-lm", "-lpthread", "-ldl"]   # -ldl: dlsym, in libc itself since glibc 2.34 (heapregion.c, actors)


# ---------------------------------------------------------------------------
# Native libraries: the system's copy, else a pinned and verified download
# ---------------------------------------------------------------------------
#
# resolve_native decides, at link time, where each library a package declared
# comes from. Windows: the OS's own libraries are always there and no
# [native] table names them; a library with a fetch table is always fetched
# (its version is the one pinned); one without is looked for in its paths and
# on LIB. Linux and macOS: pkg-config names the system's copy and its version,
# else the linker's search finds it, with no version to check; one missing or
# older than the version wanted is fetched where the manifest names a download
# for this system, and otherwise refused with what to install. Downloads are
# kept in a per-user cache, keyed by name, version and hash, and checked
# against the pinned SHA-256 each time before they are used.

@dataclass
class NativeResolved:
    """Where one native library came from, and what the link takes from it."""
    name: str
    version: str                   # the system's, "unknown" where only the linker's search found it, or the download's
    source: str                    # "system" or "fetch"
    where: str                     # system: "pkg-config <module>" or a path; fetch: the url
    digest: str                    # fetch: the SHA-256 pinned
    licence: str
    libraries: list[str] = field(default_factory=list)
    paths: list[Path] = field(default_factory=list)
    runtime: list[str] = field(default_factory=list)

    def report_line(self) -> str:
        """name, version, source and licence, tab-separated: the line of build/native.txt."""
        if self.source == "fetch":
            source = f"fetch {self.where} sha256:{self.digest}"
        else:
            source = f"system {self.where}"
        return "\t".join((self.name, self.version, source, self.licence))


def native_cache() -> Path:
    """The per-user cache of fetched native libraries: CONGO_NATIVE_CACHE, else
    %LOCALAPPDATA%\\congo\\native on Windows, else ~/.cache/congo/native."""
    named = os.environ.get("CONGO_NATIVE_CACHE")
    if named:
        return Path(named)
    local = os.environ.get("LOCALAPPDATA")
    if IS_WINDOWS and local:
        return Path(local) / "congo" / "native"
    return Path.home() / ".cache" / "congo" / "native"


def pkgconfig_probe(module: str) -> tuple[str, list[Path]] | None:
    """The version pkg-config says a module is, and the folders it adds to the
    linker's search; None where pkg-config is absent or does not know the module."""
    exe = shutil.which("pkg-config")
    if exe is None:
        return None
    try:
        version = subprocess.run([exe, "--modversion", module], capture_output=True, text=True,
                                 timeout=30)
        libs = subprocess.run([exe, "--libs-only-L", module], capture_output=True, text=True,
                              timeout=30)
    except (OSError, subprocess.SubprocessError):
        return None
    if version.returncode != 0 or libs.returncode != 0 or not version.stdout.strip():
        return None
    return version.stdout.strip(), [Path(w[2:]) for w in libs.stdout.split() if w.startswith("-L")]


def linker_search(lib: str, folders: list[Path], system: str = HOST_OS) -> Path | None:
    """The file the linker would link for a library, or None. Windows: <lib>.lib
    in the folders, then in those LIB lists. Elsewhere: lib<lib>.so (.dylib), or .a, in the
    folders, then on macOS in Homebrew's, then wherever the C compiler looks."""
    if system == "windows":
        for folder in (*folders, *env_folders("LIB")):
            if (folder / f"{lib}.lib").is_file():
                return folder / f"{lib}.lib"
        return None
    names = [f"lib{lib}.dylib" if system == "macos" else f"lib{lib}.so", f"lib{lib}.a"]
    for folder in [*folders, HOMEBREW_LIB] if system == "macos" else folders:
        for name in names:
            if (folder / name).is_file():
                return folder / name
    compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if compiler is not None:
        for name in names:
            try:
                said = subprocess.run([compiler, f"-print-file-name={name}"], capture_output=True,
                                      text=True, timeout=30).stdout.strip()
            except (OSError, subprocess.SubprocessError):
                continue
            if said and Path(said).is_absolute() and Path(said).is_file():
                return Path(said)
    return None


def native_needed(native: Native, system: str, problem: str, fetching: bool) -> MissingLibrary:
    """The refusal for a library the system does not have as wanted, and that
    nothing can fetch: what is wanted, what was found, what usually has it."""
    how = f" Install it ({native.install})." if native.install else " Install it."
    if system == "windows":
        how = (f" Put its folder on LIB or in the manifest's paths for it"
               f"{', or install it (' + native.install + ')' if native.install else ''}.")
    text = (f"the native library {native.name} {native.version} or later is needed: {problem}."
            f"{how} The manifest names no download for {system}.")
    return MissingLibrary(text, f"needs {native.name} {native.version}: {problem}")


def system_copy(native: Native, system: str) -> tuple[NativeResolved | None, str]:
    """The system's copy of a library, or None and why not."""
    folders = list(native.paths)
    version, where = "unknown", ""
    probe = (pkgconfig_probe(native.pkgconfig)
             if system != "windows" and native.pkgconfig else None)
    if probe is not None:
        version, extra = probe
        folders += [f for f in extra if f not in folders]
        where = f"pkg-config {native.pkgconfig}"
        if not version_at_least(version, native.version):
            return None, f"found version {version}, which is older than {native.version}"
    if probe is None:
        found = [linker_search(lib, folders, system) for lib in native.libraries]
        missing =[lib for lib, f in zip(native.libraries, found) if f is None]
        if missing or not native.libraries:
            where = "the linker's search" if system != "windows" else "its paths and LIB"
            return None, f"{', '.join(missing)} not found by {where}"
        where = str(found[0])
    return NativeResolved(native.name, version, "system", where, "", native.licence,
                          list(native.libraries), folders, list(native.runtime)), ""


def resolve_native(native: Native, system: str = HOST_OS) -> NativeResolved:
    """Where one library comes from, as the comment above says; a MissingLibrary
    when this machine has none as wanted and nothing is pinned to fetch."""
    problem = ""
    if not (system == "windows" and native.fetch is not None):
        have, problem = system_copy(native, system)
        if have is not None:
            return have
    if native.fetch is None:
        raise native_needed(native, system, problem, False)
    return fetch_native(native, system)


def file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def fetch_digest(fetch: Fetch) -> str:
    """The one SHA-256 that names a download: the archive's, or of the sorted
    'name=sha256' lines of its files."""
    if fetch.sha256:
        return fetch.sha256
    lines = "".join(f"{name}={digest}\n" for name, digest in sorted(fetch.files.items()))
    return hashlib.sha256(lines.encode()).hexdigest()


def download_checked(url: str, target: Path, digest: str, native: Native, folder: Path) -> None:
    """Download url to target and keep it only if its SHA-256 is digest. No
    network (or no such file) is a MissingLibrary, saying what to download
    where; a wrong hash is a CongoError, and nothing is kept."""
    folder.mkdir(parents=True, exist_ok=True)
    part = target.with_name(f"{target.name}.{os.getpid()}.{threading.get_ident()}.part")
    hasher = hashlib.sha256()
    size = 0
    try:
        with urllib.request.urlopen(url, timeout=60) as response, part.open("wb") as out:
            for block in iter(lambda: response.read(1 << 20), b""):
                hasher.update(block)
                size += len(block)
                out.write(block)
    except (OSError, ValueError) as exc:
        part.unlink(missing_ok=True)
        try:
            folder.rmdir()
        except OSError:
            pass
        text = (f"cannot download {url}: {exc}\n{native.name} {native.fetch.version} is needed,"
                f" and no copy of it is cached. With a network Congo fetches it. Without one,"
                f" download {url} (SHA-256 {digest}) and put it in {folder}")
        why = " ".join(str(exc).split())    # on one line: congo test prints it in brackets
        raise MissingLibrary(text, f"needs {native.name} {native.fetch.version}: the download failed"
                                   f" ({why}), and no copy is cached") from None
    if hasher.hexdigest() != digest:
        part.unlink(missing_ok=True)
        try:
            folder.rmdir()
        except OSError:
            pass
        raise CongoError(f"{url}: downloaded {size} bytes with SHA-256 {hasher.hexdigest()}, but"
                         f" SHA-256 {digest} is pinned for {native.name} {native.fetch.version};"
                         " nothing was kept")
    os.replace(part, target)


def zstd_decompress(source: Path, target: Path) -> None:
    """Decompress a .zst file into target: with Python's compression.zstd (3.14
    and later) where there is one, else the zstd program (Debian, Ubuntu and
    Fedora have it as the package zstd). Neither is a CongoError saying so."""
    try:
        from compression import zstd    # type: ignore[import-not-found]
    except ImportError:
        zstd = None
    if zstd is not None:
        with zstd.open(source, "rb") as src, target.open("wb") as out:
            shutil.copyfileobj(src, out)
        return
    program = shutil.which("zstd")
    if program is None:
        raise CongoError(f"{source.name}: unpacking it needs the zstd program (apt install zstd,"
                         " dnf install zstd) or Python 3.14, and neither is here")
    ran = subprocess.run([program, "-d", "-q", "-f", "-o", str(target), str(source)],
                         capture_output=True, text=True, timeout=600)
    if ran.returncode != 0:
        raise CongoError(f"{source.name}: zstd could not unpack it: {ran.stderr.strip()}")


def unpack_archive(archive: Path, into: Path) -> None:
    """Unpack a .zip, .tar.gz, .tgz or .conda into a new folder, refusing an
    archive with an entry that would land outside it or a link that points
    outside. A .conda (conda-forge's package: a zip that holds pkg-*.tar.zst,
    the files, and info-*.tar.zst, which is left packed) unpacks to its files."""
    inside = into.resolve()

    def check(name: str, link: str | None = None, hard: bool = False) -> None:
        target = (inside / name).resolve()
        reaches = (inside / link).resolve() if hard and link else (
            (target.parent / link).resolve() if link else target)
        for where in (target, reaches):
            if where != inside and inside not in where.parents:
                raise CongoError(f"{archive.name}: the entry {name} would be written outside the"
                                 " folder it unpacks into; the archive is refused")

    def extract_tar(path: Path) -> None:
        with tarfile.open(path) as t:
            members = t.getmembers()
            for m in members:
                check(m.name, m.linkname if (m.issym() or m.islnk()) else None, m.islnk())
            t.extractall(into, members=members,
                         **({"filter": "data"} if hasattr(tarfile, "data_filter") else {}))

    into.mkdir(parents=True)
    lower = archive.name.lower()
    if lower.endswith(".zip"):
        with zipfile.ZipFile(archive) as z:
            for name in z.namelist():
                check(name)
            z.extractall(into)
    elif lower.endswith((".tar.gz", ".tgz")):
        extract_tar(archive)
    elif lower.endswith(".conda"):
        with zipfile.ZipFile(archive) as z:
            inner = [n for n in z.namelist() if re.fullmatch(r"pkg-[^/\\]+\.tar\.zst", n)]
            if len(inner) != 1:
                raise CongoError(f"{archive.name}: a .conda holds one pkg-*.tar.zst, and this"
                                 f" holds {len(inner)}")
            packed = into.parent / f"{into.name}.pkg.tar.zst"
            plain = into.parent / f"{into.name}.pkg.tar"
            try:
                with z.open(inner[0]) as src, packed.open("wb") as out:
                    shutil.copyfileobj(src, out)
                zstd_decompress(packed, plain)
                extract_tar(plain)
            finally:
                packed.unlink(missing_ok=True)
                plain.unlink(missing_ok=True)
    else:
        raise CongoError(f"{archive.name}: a download that is one archive must be a .zip, .tar.gz,"
                         " .tgz or .conda")


def signature_of(path: Path) -> tuple[str, str] | None:
    """(status, signer subject) of a file's Authenticode signature, through
    PowerShell; None where PowerShell cannot be run."""
    script = ("$s = Get-AuthenticodeSignature -LiteralPath $env:CONGO_SIGNED_FILE; "
              "$s.Status.ToString(); "
              "if ($s.SignerCertificate) { $s.SignerCertificate.Subject } else { '' }")
    # Windows PowerShell finds its own modules only by its own PSModulePath: one
    # inherited from PowerShell 7 names pwsh's modules first, and
    # Get-AuthenticodeSignature's module then fails to load
    env = {k: v for k, v in os.environ.items() if k.upper() != "PSMODULEPATH"}
    env["CONGO_SIGNED_FILE"] = str(path)
    try:
        ran = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", script],
                             env=env, capture_output=True, text=True, timeout=120)
    except (OSError, subprocess.SubprocessError):
        return None
    lines = ran.stdout.splitlines()
    if ran.returncode != 0 or not lines:
        return None
    return lines[0].strip(), (lines[1].strip() if len(lines) > 1 else "")


def check_signatures(files: list[Path], signer: str, folder: Path) -> None:
    """Each DLL validly signed (Authenticode) by the organisation signer; the
    whole download is deleted when one is not. Where PowerShell cannot check,
    it says so and goes on: the pinned hash is the check that decides."""
    for dll in files:
        found = signature_of(dll)
        if found is None:
            print(f"warning: {dll.name}'s signature not checked: PowerShell's"
                  " Get-AuthenticodeSignature could not be run", file=sys.stderr)
            continue
        status, subject = found
        wrong = ""
        if status != "Valid":
            wrong = f"{dll.name}: its Authenticode signature is {status}, not Valid"
        elif f"O={signer}," not in subject + ",":
            wrong = f"{dll.name}: signed by {subject or 'nobody'}, not {signer}"
        if wrong:
            shutil.rmtree(folder, ignore_errors=True)
            raise CongoError(f"{wrong}; the download was removed")


def fetch_native(native: Native, system: str) -> NativeResolved:
    """The pinned download of a library, from the cache, or downloaded into it
    first. Every file is checked against its pinned SHA-256 before each use; one
    that fails is deleted and downloaded again, and never used."""
    fetch = native.fetch
    digest = fetch_digest(fetch)
    folder = native_cache() / native.name / f"{fetch.version}-{digest[:12]}"
    if fetch.sha256:
        items = [(fetch.url, Path(urllib.parse.urlparse(fetch.url).path).name or "download",
                  fetch.sha256)]
    else:
        items = [(fetch.url + urllib.parse.quote(name), name, h) for name, h in fetch.files.items()]
    fresh = False
    for url, name, wanted in items:
        target = folder / name
        if target.is_file() and file_sha256(target) == wanted:
            continue
        target.unlink(missing_ok=True)
        if fetch.sha256:
            shutil.rmtree(folder / "tree", ignore_errors=True)
        download_checked(url, target, wanted, native, folder)
        fresh = True
    base = folder
    if fetch.sha256:
        tree = folder / "tree"
        if not (tree / ".complete").is_file():
            partial = folder / f"tree.{os.getpid()}.{threading.get_ident()}.part"
            shutil.rmtree(partial, ignore_errors=True)
            try:
                unpack_archive(folder / items[0][1], partial)
            except CongoError:
                shutil.rmtree(folder, ignore_errors=True)
                raise
            except (OSError, zipfile.BadZipFile, tarfile.TarError) as exc:
                shutil.rmtree(folder, ignore_errors=True)
                raise CongoError(f"{items[0][1]}: cannot unpack it: {exc}") from None
            (partial / ".complete").write_text("", encoding="utf-8")
            shutil.rmtree(tree, ignore_errors=True)
            os.replace(partial, tree)
            fresh = True
        base = tree / fetch.root
    if fresh and fetch.signer and system == "windows":
        dlls = sorted(base.rglob("*.dll") if fetch.sha256 else
                      (folder / n for n in fetch.files if n.lower().endswith(".dll")))
        check_signatures(dlls, fetch.signer, folder)
    return NativeResolved(native.name, fetch.version, "fetch", fetch.url, digest, native.licence,
                          list(native.libraries),
                          [*native.paths, *(base / p for p in fetch.paths)], list(native.runtime))


def merge_natives(packages: list["Package"]) -> list[Native]:
    """The natives of the packages of a build, one for each name: where two
    declare one, the one wanting the later version, its libraries, paths and
    DLLs joined by the other's."""
    merged: dict[str, Native] = {}
    for pkg in packages:
        for native in pkg.natives:
            seen = merged.get(native.name)
            if seen is None:
                merged[native.name] = Native(**{**native.__dict__,
                                                "libraries": list(native.libraries),
                                                "paths": list(native.paths),
                                                "runtime": list(native.runtime)})
                continue
            later = version_numbers(native.version) > version_numbers(seen.version)
            head = native if later else seen
            keep = Native(**{**head.__dict__})
            keep.fetch = head.fetch or (seen if later else native).fetch
            keep.libraries = list(dict.fromkeys([*seen.libraries, *native.libraries]))
            keep.paths = list(dict.fromkeys([*seen.paths, *native.paths]))
            keep.runtime = list(dict.fromkeys([*seen.runtime, *native.runtime]))
            merged[native.name] = keep
    return list(merged.values())


def native_report(resolved: list[NativeResolved]) -> str:
    """build/native.txt: one line for each library, by name."""
    return "".join(f"{r.report_line()}\n" for r in sorted(resolved, key=lambda r: r.name))



# ---------------------------------------------------------------------------
# Runtime libraries: the DLLs a program needs beside it
# ---------------------------------------------------------------------------
#
# A package's [link] runtime list names the DLLs a program using it loads at
# run time (SDL3, OpenSSL's libssl-3 and libcrypto-3). Every executable Congo
# links gets the DLLs of every package of its build beside it, copied into
# its folder: so a program inherits them from whatever it imports, at any
# depth, and names nothing itself [Jon 3 Oct]. Windows only: elsewhere the
# list is read and nothing is copied.

def deps_folder() -> Path:
    """The fetched-dependencies folder: CONE_DEPS, else deps/ in the repository,
    which tools/deps/fetch.py fills."""
    named = os.environ.get("CONE_DEPS")
    return Path(named).resolve() if named else REPO_DEPS


def env_folders(name: str) -> list[Path]:
    """The folders an environment variable lists, ';'-separated on Windows."""
    return [Path(entry) for entry in os.environ.get(name, "").split(os.pathsep) if entry]


def runtime_folders(paths: list[Path]) -> list[Path]:
    """Where a runtime DLL is looked for, in order: the build's [link] paths,
    in the order the linker is given them; each folder in the fetched-
    dependencies folder, by name; the folders LIB lists, where an import
    library's own DLL usually sits beside it (SDL3's development kit); then
    the folders PATH lists. The first copy found is the one copied."""
    deps = deps_folder()
    fetched = (sorted((p for p in deps.iterdir() if p.is_dir()), key=lambda p: p.name)
               if deps.is_dir() else [])
    return [*paths, *fetched, *env_folders("LIB"), *env_folders("PATH")]


def find_runtime(name: str, pkg: Package, folders: list[Path], paths: list[Path],
                 table: str = "[link] runtime") -> Path:
    """The DLL a [link] runtime list names, where runtime_folders finds it first;
    one that is nowhere is an error naming it and the package that asked."""
    for folder in folders:
        candidate = folder / f"{name}.dll"
        if candidate.is_file():
            return candidate
    listed = ", ".join(str(p) for p in paths) or "none"
    raise CongoError(f"{pkg.name}'s {table} names {name}, but {name}.dll is in none"
                     f" of the folders Congo looks in: [link] paths ({listed}), then each"
                     f" folder in {deps_folder()} (python tools/deps/fetch.py fills it),"
                     f" then the folders LIB lists, then the folders PATH lists")


def dll_store_root() -> Path:
    """Where the one stored copy of each runtime DLL lives: CONGO_DLL_STORE,
    else C:/src/zz-dll-store. A program's DLL is a hard link to the stored copy,
    so worktrees share the bytes on disk instead of each holding its own."""
    return Path(os.environ.get("CONGO_DLL_STORE") or "C:/src/zz-dll-store")


def remove_target(target: Path) -> None:
    """Delete a file before it is replaced. Never write into a target in place:
    it may be a hard link, and a write goes through to every name it has."""
    try:
        target.unlink()
    except FileNotFoundError:
        pass


def stored_copy(source: Path, name: str) -> Path | None:
    """The store's copy of source's content, <store>/<sha256>/<name>, added once;
    None when the store cannot be made (the caller then copies as before)."""
    try:
        root = dll_store_root()
        if not root.parent.is_dir():
            return None
        digest = hashlib.sha256(source.read_bytes()).hexdigest()
        stored = root / digest / name
        if not stored.is_file():
            stored.parent.mkdir(parents=True, exist_ok=True)
            partial = stored.with_name(f"{name}.{os.getpid()}.part")
            shutil.copyfile(source, partial)
            os.replace(partial, stored)
        return stored
    except OSError:
        return None


def same_bytes(source: Path, target: Path) -> bool:
    return (target.is_file() and target.stat().st_size == source.stat().st_size
            and target.read_bytes() == source.read_bytes())


def copy_runtime(source: Path, into: Path, name: str) -> bool:
    """Put a runtime DLL beside a program, unless the file there is the same
    already, byte for byte; whether it did. It is a hard link to the store's
    one copy of that content; where linking fails (another volume, a FAT
    drive), a copy as before. The old file is deleted first, never written."""
    target = into / f"{name}.dll"
    if same_bytes(source, target):
        return False
    remove_target(target)
    stored = stored_copy(source, f"{name}.dll")
    if stored is not None:
        try:
            os.link(stored, target)
            return True
        except OSError:
            pass
    return copy_if_changed(source, target)


def copy_if_changed(source: Path, target: Path) -> bool:
    """Copy a file, unless the copy at target is the same already, byte for
    byte; whether it copied. The target is deleted first, so a hard link
    there is unlinked, not written through."""
    if same_bytes(source, target):
        return False
    try:
        remove_target(target)
        shutil.copyfile(source, target)
    except OSError as exc:
        raise CongoError(f"cannot copy {source} to {target}: {exc}") from None
    return True


# ---------------------------------------------------------------------------
# The build cache: a compile skipped when nothing it reads has changed
# ---------------------------------------------------------------------------
#
# A compile -- a package's, from its build description, or a package's
# kernels -- is skipped when its KEY is the one recorded beside its outputs by
# the last compile that succeeded there, and each output is still the very
# file that compile wrote. The key is a SHA-256 over everything conec reads or
# is told: the content of every file it reads (the package's sources, its
# congo.toml, the build description, each include file the description names,
# and the prelude's source where conec loads the prelude from its package
# search path), the content of conec itself and of conestd, conec's whole
# command line (the mode, the -D defines and every path), and the environment
# variables conec reads. Contents, never times. The key is written only after
# a compile succeeds, and the one there before is removed before conec runs,
# so a compile that fails or is killed leaves no key and is done again.
# Linking always runs. '--no-cache' compiles everything, and records the keys
# of what it compiled.

KEY_FORMAT = "congo build key 1"
KEY_EXT = ".key"
# The environment variables conec reads (getenv in compiler/c): each is part
# of every key
CONEC_ENV = ("CONE_PACKAGES", "CONE_LLVM_OPTIONS", "CONE_NO_NOALIAS")
# Whether a compile whose key is unchanged is skipped: '--no-cache' says not
USE_CACHE = [True]

# Where 'congo test' over a folder of packages builds the libraries they share
SHARED_FOLDER = ".congo-shared"

# The compiles of this process, by the key file they wrote: the key it recorded.
# A folder of packages under test shares its libraries (Session.home), so the
# same library is asked for by many packages; one built this run under the very
# key is not built again, and one that failed under it is not run again, even
# with --no-cache. Nothing outlives the process
RUN_BUILT: dict[str, str] = {}
RUN_FAILED: dict[str, str] = {}

# conec's and conestd's content hashes, made once in a process and again only
# where the file's size or time has changed since: conec is tens of megabytes,
# and a folder of packages builds in many sessions. The key holds the content
# hash, never the time
_TOOL_HASHES: dict[str, tuple[tuple[int, int], str]] = {}


def content_hash(path: Path) -> str:
    """The SHA-256 of a file's content, in hex."""
    digest = hashlib.sha256()
    try:
        with path.open("rb") as file:
            for chunk in iter(lambda: file.read(1 << 20), b""):
                digest.update(chunk)
    except OSError as exc:
        # One line, as the Cone Congo's fsMessage says it; a file that cannot
        # be read is never taken for a file that has not changed
        raise CongoError(f"readFile {path}: {exc.strerror or exc}") from exc
    return digest.hexdigest()


def tool_hash(path: Path) -> str:
    """conec's or conestd's content hash, or 'absent' where there is no file."""
    try:
        stat = path.stat()
    except OSError:
        return "absent"
    stamp = (stat.st_size, stat.st_mtime_ns)
    known = _TOOL_HASHES.get(str(path))
    if known is None or known[0] != stamp:
        known = (stamp, content_hash(path))
        _TOOL_HASHES[str(path)] = known
    return known[1]


def conec_command(command: list[str], lto: bool = False) -> list[str]:
    """conec's command line as it is run: the -D defines, --strip where the
    build is stripped, and --lto where a native compile is of an --lto build,
    put after the compiler."""
    defines = [arg for define in DEFINES for arg in ("-D", define)]
    strip = ["--strip"] if STRIP_DEBUG[0] else []
    layout = ["--layout"] if LAYOUT[0] else []
    every = ["--allmethods"] if ALL_METHODS[0] else []
    sanitize = [f"--sanitize={SANITIZE[0]}"] if SANITIZE[0] else []
    return [command[0], *defines, *every, *sanitize, *strip, *layout, *(["--lto"] if lto and LTO[0] else []), *command[1:]]


def key_inputs(command: list[str], env: dict[str, str],
               files: list[tuple[str, Path]]) -> list[str]:
    """The lines a key is the hash of: conec and conestd by content, conec's
    whole command line, the environment it reads, and each file it reads by
    what it is to the compile, its content and its path."""
    conec = Path(command[0])
    lines = [f"conec {tool_hash(conec)} {conec}"]
    conestd = conestd_path(conec)
    lines.append(f"conestd {tool_hash(conestd)} {conestd}")
    lines.append("command " + json.dumps(command))
    lines += [f"env {name}={env.get(name, '')}" for name in CONEC_ENV]
    for kind, path in files:
        lines.append(f"{kind} {content_hash(path) if path.is_file() else 'absent'} {path}")
    for path in embedded_files([path for _, path in files]):
        lines.append(f"embed {content_hash(path) if path.is_file() else 'absent'} {path}")
    return lines


EMBED_CALL = re.compile(rb'#embed\s*\(\s*"([^"\\\r\n]*)"')


def embedded_files(sources: list[Path]) -> list[Path]:
    """The files the sources name with '#embed("path")', each relative to the
    source that names it (conec reads them at compile time, so a change to one
    is a change to the compile), once each, in a fixed order. A '#embed' in a
    comment counts too: more than conec reads, never less."""
    found: dict[str, Path] = {}
    for source in sources:
        if source.suffix != ".cone" or not source.is_file():
            continue
        try:
            text = source.read_bytes()
        except OSError:
            continue
        if b"#embed" not in text:
            continue
        for match in EMBED_CALL.finditer(text):
            rel = match.group(1).decode("utf-8", errors="replace")
            target = Path(os.path.normpath(source.parent / rel))
            found[str(target)] = target
    return [found[name] for name in sorted(found)]


def key_of(inputs: list[str]) -> str:
    return hashlib.sha256("\n".join([KEY_FORMAT, *inputs]).encode("utf-8")).hexdigest()


def cache_fresh(key_file: Path, key: str, outputs: list[Path]) -> bool:
    """Whether the compile a key file records can stand: the key is the same,
    and each output is there and is the file that compile wrote."""
    if not USE_CACHE[0]:
        return False
    try:
        lines = key_file.read_text(encoding="utf-8").splitlines()
    except (OSError, UnicodeDecodeError):
        return False
    if lines[:2] != [KEY_FORMAT, f"key {key}"]:
        return False
    recorded = {}
    for line in lines:
        if line.startswith("output "):
            digest, _, path = line[len("output "):].partition(" ")
            recorded[path] = digest
    return all(str(out) in recorded and out.is_file() and content_hash(out) == recorded[str(out)]
               for out in outputs)


def record_key(key_file: Path, key: str, inputs: list[str], outputs: list[Path]) -> None:
    """Record a successful compile's key, with the inputs it was made from and
    the hash of each output, written whole or not at all."""
    lines = [KEY_FORMAT, f"key {key}", *inputs,
             *(f"output {content_hash(out)} {out}" for out in outputs)]
    partial = key_file.with_name(key_file.name + ".partial")
    partial.write_text("\n".join(lines) + "\n", encoding="utf-8")
    os.replace(partial, key_file)


def cone_sources(folder: Path) -> list[Path]:
    """Every .cone file in a folder, at any depth, in a fixed order: more than
    conec reads of a package it finds on its package search path, never less."""
    if not folder.is_dir():
        return []
    return sorted((p for p in folder.rglob("*.cone") if p.is_file()), key=lambda p: str(p))


def searched_sources(pkg: Package, kind: str = "searched") -> list[tuple[str, Path]]:
    """What conec may read of a package it finds on its package search path,
    rather than being told its files: its folder's name.cone, which the search
    tries first, and everything in its src/ and gpu/."""
    files = [(kind, pkg.root.parent / f"{pkg.name}.cone")]
    for folder in ("src", GPU_FOLDER):
        files += [(kind, p) for p in cone_sources(pkg.root / folder)]
    return files


# ---------------------------------------------------------------------------
# Building
# ---------------------------------------------------------------------------

def compile_unit(conec: Path, unit: Unit, out: Path, mode: str, top: bool,
                 env: dict[str, str], packages: list[Package] = (),
                 includes: Path | None = None, announce: bool = True,
                 prelude: list[tuple[str, Path]] | None = (),
                 homes: "Callable[[Package], Path] | None" = None,
                 check: bool = False) -> Path:
    """With 'check' (the package 'congo check' checks, never one it imports),
    conec runs with --check, which reports what a compile would and writes
    nothing: the build cache is neither read nor written, an earlier build's
    object and include file stand, and the object's path is returned unmade.

    Write the package's build description into build/<mode>/ and compile the
    package on its own. Every package but the one being built is a library;
    the one being built is what its manifest says. 'packages' is the unit's
    dependency closure, which the description lists for its include files.
    A library's compile writes its include file beside its object, which is
    what every package compiled after it that imports it is compiled against.
    'includes' is the folder those include files are in, where it is not 'out'
    itself: a test program is compiled into a folder of its own, against the
    include files in the package's build folder.

    The compile is skipped where its key is unchanged (above, "The build
    cache"). 'prelude' is what conec reads of core when it loads the prelude
    from its package search path, for a description with no package line for
    core; None where Congo cannot say what that is (no core in the build, so
    no CONE_PACKAGES), and the compile is never skipped.

    'homes' gives, for a package, the folder its include file is in, where
    that is not one folder ('includes' or 'out') for all of them: a folder of
    packages under test shares its libraries (Session.home). A library
    compiled into a shared folder is skipped, or its failure not repeated,
    for any later package whose key is the same (RUN_BUILT, RUN_FAILED)."""
    output = unit.pkg.output if top else "library"
    check_scan_current(unit.pkg, unit.tree)
    desc = out / f"{unit.pkg.name}.conebuild"
    desc.write_text(description(unit, mode, output, includes or out, packages, homes),
                    encoding="utf-8")
    obj = out / f"{unit.pkg.name}{LTO_EXT if LTO[0] else OBJ_EXT}"
    include = include_for(unit.pkg, out)
    outputs = [obj, include] if output == "library" else [obj]
    if check and DOCS_OUT[0] is not None:
        # 'congo doc': conec parses the package and prints its documentation
        # as JSON on stdout (compiler/c/doc/phases/docs.md); nothing is built
        if announce:
            say("Documenting", f"{unit.pkg.label()} ({unit.pkg.root})")
        if not run_conec_docs(conec_command([str(conec), "--docs", "-o", str(out), str(desc)]),
                              env, DOCS_OUT[0]):
            raise CongoError(f"could not read the documentation of {unit.pkg.name} (build description: {desc})")
        return obj
    if check:
        if announce:
            say("Checking", f"{unit.pkg.label()} ({unit.pkg.root})")
        if not run_conec(conec_command([str(conec), "--check", "-o", str(out), str(desc)]), env):
            raise CongoError(f"could not check {unit.pkg.name} (build description: {desc})")
        return obj
    command = conec_command([str(conec), "-o", str(out), str(desc)], lto=True)
    files: list[tuple[str, Path]] = []
    if not unit.pkg.lone:
        files.append(("manifest", unit.pkg.root / MANIFEST))
    files.append(("description", desc))
    files += [("source", file) for module, _ in unit.tree.walk() for file in module.files]
    imported = {dep.name: dep for dep in [*packages, *(dep for names in unit.lines.values()
                                                       for dep in names.values())]}
    files += [("include", include_for(dep, homes(dep) if homes is not None else includes or out))
              for dep in imported.values()]
    files += prelude or []
    inputs = key_inputs(command, env, files)
    key = key_of(inputs)
    key_file = out / f"{unit.pkg.name}{KEY_EXT}"
    if prelude is not None and cache_fresh(key_file, key, outputs):
        return obj
    # A shared library this run built already, under this very key: the files
    # are there (checked), so it stands even with the build cache off
    if (prelude is not None and RUN_BUILT.get(str(key_file)) == key
            and all(out_file.is_file() for out_file in outputs)):
        return obj
    if prelude is not None and RUN_FAILED.get(str(key_file)) == key:
        raise CongoError(f"could not compile {unit.pkg.name} (it failed earlier in this"
                         f" run, with the same inputs; build description: {desc})")
    # No key stands while conec runs, so a compile that fails or is killed
    # leaves none; and a library's include file is written afresh, so one left
    # by an earlier build never stands in for it
    key_file.unlink(missing_ok=True)
    include.unlink(missing_ok=True)
    if announce:
        say("Compiling", f"{unit.pkg.label()} ({unit.pkg.root})")
    if not run_conec(command, env, top or ALL_WARNINGS[0] or not in_library(unit.pkg)):
        if prelude is not None:
            RUN_FAILED[str(key_file)] = key
        raise CongoError(f"could not compile {unit.pkg.name} (build description:"
                         f" {desc})")
    if not obj.is_file():
        raise CongoError(f"conec wrote no object at {obj}")
    if output == "library" and not include.is_file():
        raise CongoError(f"conec wrote no include file for {unit.pkg.name} at {include}")
    if prelude is not None:
        record_key(key_file, key, inputs, outputs)
        RUN_BUILT[str(key_file)] = key
    return obj


# Where 'congo doc' has conec's --docs JSON written; None for every other command
DOCS_OUT: list = [None]


def run_conec_docs(command: list[str], env: dict[str, str], target: Path) -> bool:
    """Run conec --docs: its stdout, the JSON document, is written to target;
    what it said on stderr (warnings, errors) is shown."""
    result = subprocess.run(command, env=env, capture_output=True)
    said = utf8_text(result.stderr)
    chatter = [line for line in said.splitlines()
               if line.strip() and not line.startswith("Compile finished")]
    if chatter:
        print("\n".join(chatter), flush=True)
    if result.returncode == 0:
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(result.stdout)
    return result.returncode == 0


def without_warnings(lines: list[str]) -> list[str]:
    """conec's lines with each warning left out: its 'Warning N: ...' line and
    the indented source lines that follow it. Errors stay."""
    kept: list[str] = []
    skipping = False
    for line in lines:
        if line.startswith("Warning "):
            skipping = True
        elif skipping and line[:1] in (" ", "\t"):
            pass
        else:
            skipping = False
            kept.append(line)
    return kept


def in_library(pkg: Package) -> bool:
    """Whether a package comes from the library, not from the project being built:
    it is in the install's packages folder or in Congo's home (fetched)."""
    return any(pkg.root.is_relative_to(folder.resolve())
               for folder in (REPO_PACKAGES, congo_home()))


def run_conec(command: list[str], env: dict[str, str], warnings: bool = True) -> bool:
    """Run conec, its command line as conec_command made it, and show what it
    said but its closing 'Compile finished' line; whether it succeeded. With
    'warnings' false (a library package, built for an importer) its warnings
    are not shown: its errors are."""
    result = subprocess.run(command, env=env, capture_output=True)
    said = utf8_text(result.stdout) + utf8_text(result.stderr)
    chatter = [line for line in said.splitlines()
               if line.strip() and not line.startswith("Compile finished")]
    if not warnings:
        chatter = without_warnings(chatter)
    if chatter:
        print("\n".join(chatter), flush=True)
    return result.returncode == 0


# ---------------------------------------------------------------------------
# The GPU build: a package's kernels
# ---------------------------------------------------------------------------
#
# GPU compatibility is declared per package [Jon 3 Oct 2026]: [package]
# targets = ["native", "gpu"]. A package so marked whose source holds compute
# entry points ('fn @compute(64) name(...)') is compiled for the GPU as well,
# into build/<mode>/<name>.spv, a SPIR-V module for Vulkan whose kernels are
# its entry points, each named as its function is. Building for the GPU,
# Congo refuses any package it imports that is not marked, before anything
# is compiled. Every function on a GPU target is inlined into the kernel that
# calls it (memory kinds, question 2 (a)), so a kernel's build needs the
# bodies of what it calls: the packages it imports are compiled from their
# source, not against their include files. conec does that for a package it
# finds on its package search path, so the GPU build is a direct compile of
# a module written here that imports the package, with --path naming the
# folders the packages are in. Which of a marked package's features a GPU
# refuses is the compiler's to say; Congo decides only which packages may be
# compiled for the GPU.

def check_gpu_marks(unit: Unit, units: dict[str, Unit]) -> None:
    """Refuse every package unit imports, at any depth, that is not marked for
    the GPU, naming the imports that pulled each one in: every package a
    marked package imports, or, for a package with a gpu/ folder, every one
    that folder imports. The prelude, which no package imports, is not asked;
    what it holds that a GPU lacks is the compiler's to refuse where it is
    used."""
    unmarked: dict[str, str] = {}
    seen: set[str] = set()
    folder = unit.gpu_deps is not None and not unit.pkg.gpu

    def visit(here: Unit, chain: list[str]) -> None:
        start = here is unit and folder
        for name, dep in (here.gpu_deps if start else here.deps).items():
            step = (f"{here.pkg.name} imports {name} at"
                    f" {first_import(here, name, gpu_only=start).where()}")
            if not dep.gpu:
                unmarked.setdefault(name, "; ".join([*chain, step]))
            elif name not in seen:
                seen.add(name)
                visit(units[name], [*chain, step])

    visit(unit, [])
    if unmarked:
        listed = "\n".join(f"    {name}: {chain}" for name, chain in unmarked.items())
        what = f"{unit.pkg.name}'s gpu/ folder" if folder else unit.pkg.name
        raise CongoError(f"{what} is compiled for the GPU, and so is every package it"
                         f" imports, each of which must be marked for the GPU with targets ="
                         f" [\"native\", \"gpu\"] in its congo.toml; these are not:\n{listed}")


def found_on_search_path(name: str, folders: list[Path]) -> Path | None:
    """The file conec loads for 'import name' on its package search path, the
    folders in order: in each, name.cone, then a package's source root,
    name/src/name.cone, then name/name.cone (fileFindPackage)."""
    for folder in folders:
        for candidate in (folder / f"{name}.cone", folder / name / "src" / f"{name}.cone",
                          folder / name / f"{name}.cone"):
            if candidate.is_file():
                return candidate
    return None


def gpu_search_folders(unit: Unit, packages: list[Package], core: Package,
                       lead: list[Path]) -> list[Path]:
    """The folders a GPU build hands conec's --path: 'lead' first (a gpu/
    folder, whose modules the build imports by name), then the folder each
    package it compiles is in, but the packages folder (core's), which conec
    searches last anyway. Checked: conec must find each package where Congo
    found it, which needs each in a folder named for it, and none hidden by
    another of its name earlier on the path (a gpu/ module among them)."""
    packages_folder = core.root.parent
    folders: list[Path] = list(lead)
    for pkg in packages:
        folder = pkg.root.parent
        if folder != packages_folder and folder not in folders:
            folders.append(folder)
    searched = [*folders, packages_folder]
    for pkg in packages:
        found = found_on_search_path(pkg.name, searched)
        if found is None or os.path.normcase(found.resolve()) != os.path.normcase(pkg.src.resolve()):
            there = f"finds {found}" if found is not None else f"finds no {pkg.name}"
            hint = (f"; it looks for a package in a folder named for it, and {pkg.name} is in"
                    f" {pkg.root}" if pkg.root.name != pkg.name else "")
            raise CongoError(f"{unit.pkg.name}'s GPU build compiles {pkg.name} from its source,"
                             f" which conec finds by its name on its package search path"
                             f" ({', '.join(str(f) for f in searched)}): there it {there},"
                             f" not {pkg.src}{hint}")
    return folders


GPU_MODULE = """\
// The GPU build of {name}, written by Congo for conec; rewritten on every
// build. {name}'s compute entry points are the kernels of {name}{ext}.

mod {module};

import {name};
"""


GPU_FOLDER_MODULE = """\
// The GPU build of {name}'s gpu/ folder, written by Congo for conec; rewritten
// on every build. Its compute entry points are the kernels of {name}{ext}. Each
// module of gpu/ is imported, after the modules of gpu/ it imports, and found
// on the package search path, which gpu/ leads.

mod {module};
{imports}"""


def gpu_closure(unit: Unit, units: dict[str, Unit], core: Package) -> list[Package]:
    """What a gpu/ folder's GPU build compiles from source: the packages the
    folder imports and everything they import, each after what it imports,
    the prelude first, after what it imports itself (libc)."""
    seen: dict[str, Package] = {}

    def visit(pkg: Package) -> None:
        for name, dep in units[pkg.key].deps.items():
            if name not in seen:
                visit(dep)
                seen[name] = dep

    visit(core)
    seen[PRELUDE] = core
    for name, dep in (unit.gpu_deps or {}).items():
        if name not in seen:
            visit(dep)
            seen[name] = dep
    return list(seen.values())


def gpu_module_order(tree: Module) -> list[Module]:
    """The modules of gpu/, the root's submodules drawn from it, each after
    those of them it extends or imports: the order the GPU build imports them
    in, so that each is compiled into the module, not only declared (an
    import conec meets first beside its importer's file is declared alone)."""
    mine = {m.name: m for m in tree.children if m.gpu}
    order: list[Module] = []
    done: set[str] = set()

    def visit(module: Module) -> None:
        done.add(module.name)
        needs = [module.extends] if module.extends is not None else []
        for imp in [*needs, *module.imports]:
            if imp.name in mine and imp.name not in done:
                visit(mine[imp.name])
        order.append(module)

    for module in mine.values():
        if module.name not in done:
            visit(module)
    return order


def compile_gpu(conec: Path, unit: Unit, units: dict[str, Unit], core: Package, out: Path,
                mode: str, env: dict[str, str], check: bool = False) -> Path:
    """With 'check', conec runs with --check, writes nothing and the cache is
    left alone; the module it checks is still written under out/gpu/.

    Compile a package's kernels into out/<name>.spv: a direct conec compile,
    for SPIR-V's Vulkan form, in out/gpu/<name>/, of a module written here,
    so that what it imports is found on the package search path and compiled
    from its source. For a marked package, the module imports the package;
    for a package with a gpu/ folder, it imports each module of gpu/ by name,
    gpu/ leading the search path, and src/ is never compiled for the GPU."""
    pkg = unit.pkg
    module = f"{pkg.name}_gpu"
    if unit.gpu_deps is not None:
        packages = gpu_closure(unit, units, core)
        gpu_folder = pkg.root / GPU_FOLDER
        folders = gpu_search_folders(unit, packages, core, [gpu_folder])
        imports = "".join(f"\nimport {m.name};" for m in gpu_module_order(unit.tree))
        text = GPU_FOLDER_MODULE.format(name=pkg.name, module=module, ext=SPV_EXT,
                                        imports=imports + "\n" if imports else "")
        shown_root = gpu_folder
    else:
        packages = closure(unit, units, core)
        folders = gpu_search_folders(unit, [unit.pkg, *packages], core, [])
        text = GPU_MODULE.format(name=pkg.name, module=module, ext=SPV_EXT)
        shown_root = pkg.root
    work = out / "gpu" / pkg.name
    work.mkdir(parents=True, exist_ok=True)
    source = work / f"{module}.cone"
    source.write_text(text, encoding="utf-8")
    spv = out / f"{pkg.name}{SPV_EXT}"
    written = work / f"{module}{SPV_EXT}"
    command = [str(conec), f"--triple={GPU_TRIPLE}"]
    if mode == "debug":
        command.append("--debug")
    if folders:
        command.append("--path=" + ";".join(str(f) for f in folders))
    if check:
        say("Checking", f"{pkg.label()} for the GPU ({shown_root})")
        if not run_conec(conec_command([*command, "--check", "-o", str(work), str(source)]), env):
            raise CongoError(f"could not check {pkg.name} for the GPU ({source})")
        return spv
    command = conec_command([*command, "-o", str(work), str(source)])
    # The key (above, "The build cache") holds what conec may read of each
    # package it finds on its search path and compiles from source, more than
    # it reads, never less: the gpu/ folder's modules where that is what is
    # compiled, else the marked package's, and those of every package of the
    # closure, core's among them
    files: list[tuple[str, Path]] = [("manifest", pkg.root / MANIFEST), ("module", source)]
    if unit.gpu_deps is not None:
        files += [("searched", p) for p in cone_sources(pkg.root / GPU_FOLDER)]
    else:
        files += searched_sources(pkg)
    compiled = {dep.name: dep for dep in [core, *packages] if dep.key != pkg.key}
    for dep in compiled.values():
        files += searched_sources(dep)
    inputs = key_inputs(command, env, files)
    key = key_of(inputs)
    key_file = work / f"{module}{KEY_EXT}"
    if cache_fresh(key_file, key, [spv]):
        return spv
    key_file.unlink(missing_ok=True)
    spv.unlink(missing_ok=True)
    written.unlink(missing_ok=True)
    say("Compiling", f"{pkg.label()} for the GPU ({shown_root})")
    if not run_conec(command, env):
        raise CongoError(f"could not compile {pkg.name} for the GPU ({source})")
    if not written.is_file():
        raise CongoError(f"conec wrote no SPIR-V module at {written}")
    os.replace(written, spv)
    record_key(key_file, key, inputs, [spv])
    return spv


def validate_kernels(spv: Path) -> tuple[bool | None, str]:
    """spirv-val's verdict on a package's kernels, for Vulkan 1.3, and what it
    said; None where spirv-val (the Vulkan SDK's) is not on PATH."""
    validator = shutil.which("spirv-val")
    if validator is None:
        return None, ""
    result = subprocess.run([validator, "--target-env", "vulkan1.3", str(spv)],
                            capture_output=True)
    return result.returncode == 0, utf8_text(result.stdout) + utf8_text(result.stderr)


def mode_folder(mode: str) -> str:
    """The folder name of a build mode: a release build that is not optimised
    across its packages has a folder of its own, so that neither build's files
    are the other's to rebuild."""
    return mode + "-nolto" if mode == "release" and not LTO[0] else mode


def build_folder(pkg: Package, mode: str) -> Path:
    folder = mode_folder(mode)
    if not pkg.lone:
        return pkg.root / "build" / folder
    # A missing compiler is reported at the compile, after the source's errors
    try:
        conec: Path | None = find_conec()
    except CongoError:
        conec = None
    return lone_build_root(pkg.src, conec) / folder


def lone_build_root(file: Path, conec: Path | None = None) -> Path:
    """A lone file's build goes under the Congo home, not beside the file: the
    folder a lone file sits in is nobody's package, and may well hold a 'build'
    folder of its own that 'congo clean' must not delete. With the compiler
    given, the folder is that compiler's own, <file>-<hash>/<c8>/, c8 being the
    first 8 hex digits of conec's content hash, so that two compilers building
    one file keep separate builds instead of rebuilding over each other.
    Without it, the folder of all of them, which 'congo clean' removes."""
    spelled = str(file.resolve())
    digest = hashlib.sha1((spelled.lower() if IS_WINDOWS else spelled).encode()).hexdigest()[:10]
    root = congo_home() / "lone" / f"{file.stem}-{digest}"
    return root / tool_hash(conec)[:8] if conec is not None else root


LINKER_LOCK = threading.Lock()
# One lock for every library of the shared folder, not one each: checking a
# library rewrites its generated files, which a thread compiling a dependent
# of it is reading
SHARED_LOCK = threading.Lock()


class Session:
    """The compiles of one build folder, and its link. A package is compiled at
    most once in a session: 'congo test' builds the package, then each test
    program against the objects and include files that build left, compiling
    only what a test imports that the package does not (stdio, say)."""

    def __init__(self, registry: Registry, out: Path, mode: str,
                 shared: Path | None = None, own: str | None = None):
        self.registry = registry
        self.out = out
        self.mode = mode
        # Under 'congo test' over a folder of packages: the folder the run's
        # libraries are built in, once each, and the key of the package under
        # test, which is built in 'out' as ever. None: every package in 'out'
        self.shared = shared
        self.own = own
        self.objs: dict[str, Path] = {}      # each library compiled into 'out'
        self.spvs: dict[str, Path] = {}      # each package's kernels compiled into 'out'
        self.gpu_checked: set[str] = set()   # packages whose imports were checked for the GPU
        self.warned: set[str] = set()
        self._conec: Path | None = None
        self._linker: Linker | None = None
        self.natives: dict[str, NativeResolved] = {}   # the native libraries linked so far, by name
        self.natives_lock = threading.Lock()

    def native_libraries(self, units: list[Unit]) -> list[NativeResolved]:
        """The native libraries of these units' packages, each resolved once for
        the session (a package that declares one already linked reuses it)."""
        found = []
        for native in merge_natives([u.pkg for u in units]):
            with self.natives_lock:
                seen = self.natives.get(native.name)
            if seen is None or seen.libraries != native.libraries:
                seen = resolve_native(native)
            found.append(seen)
        return found

    def write_native_report(self, found: list[NativeResolved]) -> None:
        """build/native.txt: every native library of every program the session
        linked, one line each (what native_report says)."""
        with self.natives_lock:
            self.natives.update({r.name: r for r in found})
            text = native_report(list(self.natives.values()))
            report = self.out.parent / "native.txt"
            if not report.is_file() or report.read_text(encoding="utf-8") != text:
                report.write_text(text, encoding="utf-8", newline="\n")

    @property
    def conec(self) -> Path:
        """Found at the first compile, after the imports are resolved, so that an
        error in the source is reported before anything about the machine."""
        if self._conec is None:
            self._conec = find_conec()
        return self._conec

    def home(self, pkg: Package) -> Path:
        """The folder a package is compiled into, and its include file is
        found in. Alone, 'out'. Sharing, the package under test is built in
        'out' as ever; every other package of the build in a folder of its own
        in the shared one, named for the package and where its source is, so two
        packages of one name never meet. The same folder serves every package
        tested, which is the point: a library is compiled once (its key decides
        whether it is again), and nothing is linked to a library built for
        another configuration, since the shared folder is named for the mode,
        the -D defines and --strip."""
        if self.shared is None or pkg.key == self.own or pkg.lone:
            return self.out
        where = hashlib.sha256(str(pkg.root).encode("utf-8")).hexdigest()[:8]
        return self.shared / f"{pkg.name}-{where}"

    def compile(self, order: list[Unit], top: Package, top_out: Path | None = None,
                announce: bool = True, check: bool = False) -> list[Path]:
        """Compile every unit of the order not compiled already, each after what
        it imports; return the objects in the order's order. 'top' gets the
        output its manifest says, into 'top_out' where that is given (a test
        program's own folder); every other package is a library, into 'out'."""
        conec = self.conec
        self.out.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ)
        # Every package after core loads the prelude from core's generated include
        # file, which its package line names. core's own compile has no such line,
        # and loads the prelude from the package search path, which must give the
        # very file core is compiled from, or the two are two modules named core: so
        # the packages folder conec takes it from is the registry folder Congo found
        # core in
        core = next((u.pkg for u in order if u.pkg.name == PRELUDE), None)
        if core is not None:
            env["CONE_PACKAGES"] = str(core.root.parent)
        # An include file written by hand at a package's root is no longer read:
        # say so, once, so that nobody edits it expecting it to count
        for unit in order:
            if (not unit.pkg.lone and unit.pkg.hand_include.is_file()
                    and unit.pkg.name not in self.warned):
                self.warned.add(unit.pkg.name)
                print(f"warning: {unit.pkg.hand_include} is not used: a package's importers"
                      f" compile against the include file its own compile generates,"
                      f" build/<mode>/{unit.pkg.name}.cone", file=sys.stderr)
        by_name = {unit.pkg.key: unit for unit in order}
        # Before anything is compiled: a package compiled for the GPU, and a
        # marked package being built, import only packages marked for it
        for unit in order:
            if ((unit.kernels or (unit.pkg is top and (unit.pkg.gpu
                                                        or unit.gpu_deps is not None)))
                    and unit.pkg.key not in self.gpu_checked):
                check_gpu_marks(unit, by_name)
                self.gpu_checked.add(unit.pkg.key)
        objs = []
        for unit in order:
            is_top = unit.pkg is top
            if not is_top and unit.pkg.key in self.objs:
                objs.append(self.objs[unit.pkg.key])
                continue
            into = top_out if is_top and top_out is not None else self.home(unit.pkg)
            if (is_top and into == self.out and top.lone
                    and any(u.pkg.name == top.name for u in order if u.pkg is not top)):
                # A program named like a package it reaches (Bug 24): the files
                # of its compile are named for the module, and would be the
                # package's own, beside which they would otherwise be written
                into = self.out / "program"
            into.mkdir(parents=True, exist_ok=True)
            packages = closure(unit, by_name, core)
            # A description with no package line for core (core's own, and
            # those of what core imports) has conec load the prelude from the
            # packages folder CONE_PACKAGES names: what it reads there is part
            # of the key. With no core in the build there is no CONE_PACKAGES,
            # and Congo cannot say what conec reads, so that compile is never
            # skipped
            if any(dep.name == PRELUDE for dep in packages):
                prelude: list[tuple[str, Path]] | None = []
            elif core is None:
                prelude = None
            else:
                prelude = searched_sources(core, "prelude")
            # A library in the shared folder is compiled by one thread at a
            # time ('congo test --jobs'): the next finds it current
            with (SHARED_LOCK if not is_top and self.shared is not None
                  else contextlib.nullcontext()):
                obj = compile_unit(conec, unit, into, self.mode, is_top, env,
                                   packages, self.out, announce or not is_top, prelude,
                                   self.home, check=check and is_top)
            if not is_top or (into == self.out and unit.pkg.output == "library"):
                self.objs[unit.pkg.key] = obj
            objs.append(obj)
        # Then the kernels of each marked package that has them, once a
        # session, into the build folder, beside its object
        for unit in order:
            if unit.kernels and core is not None and unit.pkg.key not in self.spvs:
                self.spvs[unit.pkg.key] = compile_gpu(conec, unit, by_name, core, self.out,
                                                       self.mode, env,
                                                       check=check and unit.pkg is top)
        return objs

    def lto_link(self, bitcode: list[Path], exe: Path, announce: bool) -> list[Path]:
        """An --lto build's modules, as bitcode, made into the objects the
        linker takes: one conec ThinLTO link over all of them, which writes
        <i>.obj for the i-th into a folder beside the program, which also keeps
        conec's cache of the objects it made, so that the next link generates
        only what changed."""
        folder = exe.parent / f"{exe.stem}.lto"
        folder.mkdir(parents=True, exist_ok=True)
        started = time.time()
        command = [str(self.conec), "--lto-link", "-o", str(folder), *map(str, bitcode)]
        if not run_conec(command, dict(os.environ)):
            raise CongoError(f"the ThinLTO link failed: {' '.join(command)}")
        if announce:
            say("Optimising", f"{len(bitcode)} modules (ThinLTO, {time.time() - started:.1f}s)")
        return [folder / f"{i}{OBJ_EXT}" for i in range(len(bitcode))]

    def link(self, order: list[Unit], objs: list[Path], exe: Path,
             announce: bool = True, cnmalloc: bool = True) -> None:
        if self._linker is None:
            # Captures Visual Studio's environment, cached in a file: once at a time
            with LINKER_LOCK:
                conestd = find_conestd(self.conec)
                if SANITIZE[0]:
                    conestd = sanitized_conestd(self.conec, SANITIZE[0],
                                                sanitize_cc(shutil.which("cc") or "cc"))
                self._linker = Linker(conestd)
        linker = self._linker
        # The program's object first, then the packages it imports, last built first;
        # and the C libraries every one of them names, in the same order, each once.
        # A C package's own object is linked like any other: it defines nothing
        # (as core's does not), and so needs no case of its own
        units = [order[-1], *reversed(order[:-1])]
        # The native libraries of the build, where each comes from: the system's, or the cached download
        try:
            natives = self.native_libraries(units)
        except CongoError:
            exe.unlink(missing_ok=True)
            raise
        libraries = list(dict.fromkeys([*(lib for u in units for lib in u.pkg.libraries),
                                        *(lib for r in natives for lib in r.libraries)]))
        paths = list(dict.fromkeys([*(p for u in units for p in u.pkg.link_paths),
                                    *(p for r in natives for p in r.paths)]))
        # The runtime DLLs every one of them names, each once, found before the
        # link: a missing one stops the build with no program linked, an
        # earlier build's removed, as a failed link leaves none
        runtime: dict[str, Path] = {}
        if IS_WINDOWS:
            folders = runtime_folders(paths)
            who, dll, nonos = "", "", False    # the package whose DLL is not found, and which
            try:
                for u in units:
                    for name in u.pkg.runtime:
                        if name not in runtime:
                            who, dll = u.pkg.name, name
                            nonos = any(lib.lower() not in OS_LIBRARIES for lib in u.pkg.libraries)
                            runtime[name] = find_runtime(name, u.pkg, folders, paths)
                for r in natives:
                    for name in r.runtime:
                        if name not in runtime:
                            who, dll, nonos = r.name, name, True
                            runtime[name] = find_runtime(name, units[0].pkg, folders, paths,
                                                         f"[native.{r.name}] runtime")
            except CongoError as exc:
                try:
                    exe.unlink(missing_ok=True)
                except OSError:
                    pass
                if nonos:
                    raise MissingLibrary(str(exc), f"needs {who}: {dll}.dll is not"
                                         " found") from None
                raise
        extra: list[str] = []
        if cnmalloc and cnmalloc_wanted(None):
            if link_env_has_cnmalloc():
                say_once("linkenv", "congo: _LINK_ already names cn.lib, so cnmalloc is not added"
                                    " a second time")
            else:
                cn = cnmalloc_lib(self.conec)
                if cn is not None:
                    # at the end of the line, where _LINK_ puts it: after the objects and conestd,
                    # before the default libraries
                    extra.append(str(cn))
        linked = [objs[-1], *reversed(objs[:-1])]
        if LTO[0]:
            linked = self.lto_link(linked, exe, announce)
        if announce:
            say("Linking", shown(exe))
        exe.unlink(missing_ok=True)
        # The PDB of an earlier link is no part of this one's, nor is an
        # incremental link's .ilk
        exe.with_suffix(".pdb").unlink(missing_ok=True)
        if IS_WINDOWS:
            exe.with_suffix(".ilk").unlink(missing_ok=True)

        def run_link() -> tuple[list[str], int | None, str]:
            command = linker.command(linked, exe, libraries, paths, release=self.mode == "release",
                                     strip=STRIP_DEBUG[0], extra=extra)
            try:
                result = subprocess.run(command, env=linker.env, capture_output=True)
            except OSError as exc:
                return command, None, f"{command[0]} could not run: {exc}\n"
            return (command, result.returncode,
                    console_text(result.stdout) + console_text(result.stderr))

        command, code, said = run_link()
        again = ""
        # A link that failed the way a stale Visual Studio environment makes
        # one fail is tried once more, in the environment captured afresh
        if code != 0 and linker.environmental(said, code, libraries) and linker.recapture():
            command, code, said = run_link()
            again = ("\n(linked twice: the second time in Visual Studio's environment captured"
                     " again from vcvars64.bat)")
        if code != 0:
            named = "; ".join(f"{u.pkg.name} names {', '.join(u.pkg.all_libraries)}"
                              for u in units if u.pkg.all_libraries)
            where = ("the folders the LIB environment variable lists" if IS_WINDOWS
                     else "the linker's own search path")
            hint = (f"\nC libraries linked ({named}): the linker looks for each in the"
                    f" folders [link] paths names, then in {where}" if named else "")
            if "ngtcp2" in said:
                hint += NGTCP2_HINT
            failed = f"link failed:\n{' '.join(command)}\n{said}{hint}{again}"
            absent = missing_library(said, [u.pkg for u in order])
            if absent is not None:
                raise MissingLibrary(failed, f"needs {absent[0]}: library {absent[1]} is not"
                                     " found")
            raise CongoError(failed)
        self.write_native_report(natives)
        for name, source in runtime.items():
            if copy_runtime(source, exe.parent, name) and announce:
                say("Copying", shown(source))
        # The kernels of every package of the build, each beside the program
        # as a runtime DLL is, where gpuwork's readSpirv finds it by its name
        for u in units:
            spv = self.spvs.get(u.pkg.key)
            if spv is not None and spv.parent != exe.parent:
                if copy_if_changed(spv, exe.parent / spv.name) and announce:
                    say("Copying", shown(spv))


def refuse_host(pkg: Package, host: str | None = None) -> None:
    """Stop before compiling when a package's manifest says [package] os and the
    system Congo runs on is not one of them: 'sdl runs on Windows only'. A
    manifest that does not say is not asked."""
    host = host or HOST_OS
    if host in pkg.os or tuple(pkg.os) == DEFAULT_OS:
        return
    names = [{"macos": "macOS"}.get(o, o.capitalize()) for o in pkg.os]
    where = " and ".join(names) + (" only" if len(names) < 3 else "")
    raise CongoError(f"{pkg.name} runs on {where}, and this is {host}")


def build(pkg: Package, mode: str, session: Session | None = None) -> Path:
    """Build pkg and everything it imports; return the executable, or for a
    library its object."""
    if pkg.output != "library":
        require_linker()
    if session is None:
        session = Session(open_registry(), build_folder(pkg, mode), mode)
    restore(pkg, session.registry)
    order = build_order(pkg, session.registry)
    for unit in order:
        refuse_host(unit.pkg)
    objs = session.compile(order, pkg)
    if pkg.output == "library":
        spv = session.spvs.get(pkg.name)
        kernels = f" and kernels {shown(spv)}" if spv is not None else ""
        say("Finished", f"{mode} library object {shown(objs[-1])}{kernels}")
        return objs[-1]
    exe = session.out / f"{pkg.name}{EXE_EXT}"
    session.link(order, objs, exe, cnmalloc=cnmalloc_wanted(pkg))
    say("Finished", f"{mode} {shown(exe)}")
    return exe


def check_package(pkg: Package, mode: str) -> None:
    """Build what pkg imports, as build does, and have conec check pkg itself:
    every error a compile of it gives, with nothing written for it and nothing
    linked."""
    session = Session(open_registry(), build_folder(pkg, mode), mode)
    restore(pkg, session.registry)
    order = build_order(pkg, session.registry)
    session.compile(order, pkg, check=True)
    say("Checked", f"{mode} {pkg.label()} ({pkg.root})")


def lone_package(file: Path) -> Package:
    """A lone file with no manifest is a program of one module, named by its
    'mod' line. A file with none is named by the file here, and the compiler
    refuses it for the missing line (ErrorNoModDcl)."""
    file = file.resolve()
    if not file.is_file():
        raise CongoError(f"no file {file}")
    header = scan_header(file)
    name = header.mod or file.stem
    if header.mod is None and name_fault(name):
        raise CongoError(f"{file}: with no 'mod' line it is named by its file:"
                         f" '{name}' {name_fault(name)}; give the file a 'mod' line")
    if name_fault(name):
        raise CongoError(f"{file}: 'mod {name}': '{name}' {name_fault(name)}; rename the"
                         f" module, and the file where it is named for it")
    return Package(name, None, "executable", file.parent, file, lone=True)


def current_package_manifest() -> Path:
    manifest = find_manifest(Path.cwd())
    if manifest is None:
        raise CongoError(f"no {MANIFEST} in this folder or any above it; 'congo new <name>'"
                         f" makes a package, and 'congo run <file.cone>' runs a lone file")
    return manifest


def current_package() -> Package:
    return read_manifest(current_package_manifest())


# ---------------------------------------------------------------------------
# Commands
# ---------------------------------------------------------------------------

PROGRAM_TEMPLATE = """\
// {name}: a program. 'congo run' builds it and runs it.

mod {name};

import stdio;

fn main() i32 {{
  stdio.print <- "Hello, world!\\n";
  0i32
}}
"""

LIBRARY_TEMPLATE = """\
// {name}: a library package. A program imports it by name, and is compiled
// against its include file, which compiling {name} generates from this source:
// build/<mode>/{name}.cone, beside its object.

mod {name};

pub fn answer() i64 {{
  42i64
}}
"""


# Said after a link that names ngtcp2 as missing, in place of the bare linker
# failure: the package quic links C libraries a checkout does not carry
NGTCP2_HINT = ("\nquic needs deps: run tools/deps/fetch.py openssl-headers +"
               " tools/deps/build_ngtcp2.py")


def make_package(root: Path, name: str, lib: bool, existing: bool) -> None:
    """The folders and files of a new package at root. For 'init' (existing),
    the folder is there already, and a source file in it is never overwritten."""
    output = "library" if lib else "executable"
    (root / "src").mkdir(parents=True, exist_ok=existing)
    (root / "tests").mkdir(exist_ok=existing)
    (root / MANIFEST).write_text(
        f'[package]\nname = "{name}"\nversion = "0.1.0"\noutput = "{output}"\n',
        encoding="utf-8")
    template = LIBRARY_TEMPLATE if lib else PROGRAM_TEMPLATE
    root_file = root / "src" / f"{name}.cone"
    if not (existing and root_file.exists()):
        root_file.write_text(template.format(name=name), encoding="utf-8")
    say("Created", f"{output} package {name} ({shown(root)})")


def cmd_new(args: argparse.Namespace) -> int:
    name = args.name
    if name_fault(name):
        raise CongoError(f"'{name}' {name_fault(name)}")
    root = Path(args.path or name).resolve()
    if root.exists():
        raise CongoError(f"{root} already exists")
    make_package(root, name, args.lib, existing=False)
    return 0


def cmd_init(args: argparse.Namespace) -> int:
    """'congo init': the package of the current folder, which exists already;
    named by the folder unless a name is given."""
    root = Path.cwd().resolve()
    name = args.name or root.name
    if name_fault(name):
        raise CongoError(f"'{name}' {name_fault(name)}"
                         + ("" if args.name else "; 'congo init <name>' names the package"))
    if (root / MANIFEST).exists():
        raise CongoError(f"{root / MANIFEST} exists already: this folder is a package")
    make_package(root, name, args.lib, existing=True)
    return 0


def cmd_build(args: argparse.Namespace) -> int:
    build(current_package(), "release" if args.release else "debug")
    return 0


def cmd_layout(args: argparse.Namespace) -> int:
    """Build this package with conec's --layout, which prints each struct and enum's
    size, alignment, field offsets and padding bytes, marking a struct padded by a
    quarter of its size or more PADDED. It changes nothing in what the build makes.
    Every compile of the build prints its own, so nothing is taken from the cache."""
    LAYOUT[0] = True
    USE_CACHE[0] = False
    build(current_package(), "release" if args.release else "debug")
    return 0


def cmd_check(args: argparse.Namespace) -> int:
    check_package(current_package(), "release" if args.release else "debug")
    return 0


def cmd_native(args: argparse.Namespace) -> int:
    """'congo native': where each native library of this package, or of a lone
    file, and of what it imports, comes from: the report build/native.txt holds,
    with nothing compiled. A library to download is downloaded now."""
    pkg = lone_package(Path(args.file)) if args.file else current_package()
    registry = open_registry()
    restore(pkg, registry)
    order = build_order(pkg, registry)
    for unit in order:
        refuse_host(unit.pkg)
    found = [resolve_native(native) for native in merge_natives([u.pkg for u in order])]
    print(native_report(found), end="")
    return 0


def doc_package(pkg: Package) -> Path:
    """'congo doc' for one package: conec --docs on its sources writes
    build/doc/<name>.json, tools/library/build_docs.py its page beside it, and
    the missing-docs summary is printed. Returns the page."""
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "library"))
    import build_docs
    folder = pkg.root / "build" / "doc"
    target = folder / f"{pkg.name}.json"
    DOCS_OUT[0] = target
    try:
        check_package(pkg, "debug")
    finally:
        DOCS_OUT[0] = None
    data = json.loads(target.read_text(encoding="utf-8"))
    page = folder / f"{pkg.name}.html"
    css = Path(__file__).resolve().parents[2] / "doc" / "manual" / "standard.css"
    if css.is_file():
        shutil.copyfile(css, folder / "standard.css")
    page.write_text(build_docs.render(data), encoding="utf-8")
    say("Wrote", f"{target}")
    say("Wrote", f"{page}")
    print(build_docs.summary_text(data))
    return page


def cmd_doc(args: argparse.Namespace) -> int:
    if args.all:
        folder = Path(__file__).resolve().parents[2] / "packages"
        pages = [doc_package(read_manifest(m)) for m in sorted(folder.glob(f"*/{MANIFEST}"))]
        page = pages[0] if pages else None
    else:
        page = doc_package(current_package())
    if args.open and page is not None:
        import webbrowser
        webbrowser.open(page.as_uri())
    return 0


BACKTRACE_HEADER = "stack backtrace:"
# One frame a panic wrote (conestd's backtrace.c and panic.cone): '  N: 0xADDR module+0xOFF'
BACKTRACE_FRAME = re.compile(r"^\s*(\d+): (0x[0-9a-fA-F]+) (\S+)\+0x([0-9a-fA-F]+)\s*$")
_symbolizer_cache: list = []


def child_env() -> dict[str, str]:
    """The environment a program Congo runs gets: CONE_BACKTRACE on (unless the
    caller set it), so a panic writes the frames Congo then names."""
    env = dict(os.environ)
    env.setdefault("CONE_BACKTRACE", "1")
    return env


def find_symbolizer() -> tuple[str, str] | None:
    """('llvm-symbolizer' or 'addr2line', its path), or None."""
    if _symbolizer_cache:
        return _symbolizer_cache[0]
    found = None
    names = ("llvm-symbolizer", "llvm-symbolizer-23")
    for name in names:
        path = shutil.which(name)
        if path:
            found = ("llvm-symbolizer", path)
            break
    if not found:
        homes = sorted(Path("C:/LLVM").glob("*/bin"), reverse=True) if IS_WINDOWS else \
            sorted(Path("/usr/lib").glob("llvm-*/bin"), reverse=True)
        for home in homes:
            for name in names:
                for ext in ("", ".exe"):
                    if (home / (name + ext)).is_file():
                        found = ("llvm-symbolizer", str(home / (name + ext)))
                        break
                if found:
                    break
            if found:
                break
    if not found:
        path = shutil.which("addr2line")
        if path:
            found = ("addr2line", path)
    _symbolizer_cache.append(found)
    return found


def backtrace_blocks(lines: list[str]) -> list[tuple[int, int]]:
    """The (first, end) line indexes of each backtrace block a panic wrote: its
    header line and the frame lines after it."""
    blocks = []
    i = 0
    while i < len(lines):
        if lines[i].strip() == BACKTRACE_HEADER:
            j = i + 1
            while j < len(lines) and BACKTRACE_FRAME.match(lines[j]):
                j += 1
            blocks.append((i, j))
            i = j
        else:
            i += 1
    return blocks


def without_backtrace(text: str) -> str:
    """Stderr without its backtrace blocks, as a test's .err file is compared:
    frames hold addresses, which no file can pin."""
    lines = text.replace("\r\n", "\n").split("\n")
    for first, end in reversed(backtrace_blocks(lines)):
        del lines[first:end]
    return "\n".join(lines)


def symbolize(exe: Path, offsets: list[int]) -> list[list[tuple[str, str]]] | None:
    """For each offset (an address in exe, relative to its load base) the
    (function, 'file:line') entries, innermost inlined one first; or None
    when no symboliser worked."""
    tool = find_symbolizer()
    if not tool:
        return None
    kind, path = tool
    try:
        if kind == "llvm-symbolizer":
            cmd = [path, f"--obj={exe}", "--relative-address", "-f", "-i", "-C"]
            done = subprocess.run(cmd, input="".join(f"0x{a:x}\n" for a in offsets),
                                  capture_output=True, text=True, timeout=120)
            if done.returncode != 0:
                return None
            groups = done.stdout.replace("\r\n", "\n").split("\n\n")
            result = []
            for group in groups[:len(offsets)]:
                rows = group.strip("\n").split("\n")
                result.append([(rows[k], rows[k + 1]) for k in range(0, len(rows) - 1, 2)
                               if rows[k] and not rows[k].startswith("?? ")])
            return result if len(result) == len(offsets) else None
        result = []
        for a in offsets:
            done = subprocess.run([path, "-f", "-i", "-C", "-e", str(exe), f"0x{a:x}"],
                                  capture_output=True, text=True, timeout=60)
            if done.returncode != 0:
                return None
            rows = done.stdout.replace("\r\n", "\n").strip("\n").split("\n")
            result.append([(rows[k], rows[k + 1]) for k in range(0, len(rows) - 1, 2)
                           if rows[k] != "??"])
        return result
    except (OSError, subprocess.SubprocessError):
        return None


def tidy_location(location: str) -> str:
    """'file:line' as a symboliser prints it, with no column and only the
    file's own name."""
    m = re.match(r"^(.*?):(\d+)(?::\d+)?$", location)
    if not m:
        return location
    return f"{m.group(1).replace(chr(92), '/').rsplit('/', 1)[-1]}:{m.group(2)}"


def symbolised_block(frames: list[str], exe: Path) -> list[str]:
    """A backtrace block's lines, 'stack backtrace:' first, with each frame of
    exe written 'N: function at file:line' (the frames inlined into it follow,
    the inlined ones marked) and the rest as the program wrote them. With no
    symboliser that works, the raw lines and one note."""
    parsed = [BACKTRACE_FRAME.match(line) for line in frames]
    ours = [m for m in parsed if m and m.group(3).lower() == exe.name.lower()]
    note = None
    named: dict[int, list[tuple[str, str]]] = {}
    if ours:
        # A frame is a return address: the call itself is the byte before
        found = symbolize(exe, [max(int(m.group(4), 16) - 1, 0) for m in ours])
        if found is None:
            note = ("no symbolizer worked (llvm-symbolizer, or addr2line on Linux),"
                    " so the frames are raw")
        else:
            for m, entries in zip(ours, found):
                named[int(m.group(1))] = entries
    out = [BACKTRACE_HEADER]
    for line, m in zip(frames, parsed):
        entries = named.get(int(m.group(1))) if m else None
        if not entries:
            out.append(line.rstrip())
            continue
        for k, (func, location) in enumerate(entries):
            tag = " (inlined)" if k < len(entries) - 1 else ""
            label = m.group(1) if k == 0 else " " * len(m.group(1))
            where = "" if location.startswith("??") else f" at {tidy_location(location)}"
            out.append(f"  {label}: {func}{where}{tag}")
    if note:
        out.append(f"  (note: {note})")
    return out


def show_stderr(text: str, exe: Path) -> str:
    """A program's stderr as shown to a person: each backtrace block named."""
    lines = text.replace("\r\n", "\n").split("\n")
    for first, end in reversed(backtrace_blocks(lines)):
        lines[first:end] = symbolised_block(lines[first + 1:end], exe)
    return "\n".join(lines)


def example_package(pkg: Package, name: str) -> Package | None:
    """'congo run --example <name>': examples/<name>.cone of the package of the
    current folder, resolved as 'congo run examples/<name>.cone' resolves it. With
    no name, the examples are listed and None comes back."""
    folder = pkg.root / EXAMPLES
    names = [f.stem for f in programs(folder, None)]
    if not name:
        if not names:
            raise CongoError(f"{pkg.name} has no examples (no .cone file in {shown(folder)})")
        print(f"examples of {pkg.name}:")
        for stem in names:
            print(f"  {stem}")
        return None
    name = name[:-5] if name.endswith(".cone") else name
    if name not in names:
        have = ", ".join(names) if names else "none"
        raise CongoError(f"{pkg.name} has no example '{name}' (examples: {have})")
    return lone_package(folder / f"{name}.cone")


def cmd_run(args: argparse.Namespace) -> int:
    if args.example is not None:
        if args.file:
            raise CongoError("--example names a program in this package's examples folder;"
                             " it takes no file")
        pkg = example_package(current_package(), args.example)
        if pkg is None:
            return 0
    else:
        pkg = lone_package(Path(args.file)) if args.file else current_package()
    if pkg.output != "executable":
        raise CongoError(f"{pkg.name} is a library, which has nothing to run;"
                         f" 'congo build' builds it")
    exe = build(pkg, "release" if args.release else "debug")
    say("Running", shown(exe))
    # Its stderr passes through as it comes, except a panic's backtrace block,
    # which is held until it ends and written named
    proc = subprocess.Popen([str(exe), *args.args], env=child_env(), stderr=subprocess.PIPE)
    block: list[str] | None = None

    def flush_block() -> None:
        nonlocal block
        if block is not None:
            print("\n".join(symbolised_block(block, exe)), file=sys.stderr, flush=True)
            block = None

    for raw in proc.stderr:
        line = raw.decode("utf-8", errors="replace").rstrip("\r\n")
        if block is not None and BACKTRACE_FRAME.match(line):
            block.append(line)
            continue
        flush_block()
        if line.strip() == BACKTRACE_HEADER:
            block = []
            continue
        print(line, file=sys.stderr, flush=True)
    flush_block()
    code = proc.wait()
    note = dll_note(code, exe)
    if note:
        print(note.lstrip("\n"), file=sys.stderr)
    return code


def cmd_clean(args: argparse.Namespace) -> int:
    if args.file:
        target = lone_build_root(Path(args.file))
    else:
        target = current_package().root / "build"
    if target.exists():
        shutil.rmtree(target)
        say("Removed", shown(target))
    return 0


def cmd_publish(args: argparse.Namespace) -> int:
    """Point an index at this package's current commit: write <name>.toml (name,
    git URL, commit, folder) into the index and push it. Publishing moves the pin;
    it is for whoever can push to the index, which is the credentials git has."""
    pkg = current_package()
    name = pkg.name
    indexes = [args.registry] if args.registry else registry_indexes()
    if not indexes:
        raise CongoError(f"no index registry to publish to: list one under [registry] as"
                         f" indexes = [\"<git URL>\"] in {config_path()}, or give --registry <URL>")
    top = Path(git_ok("rev-parse", "--show-toplevel", cwd=pkg.root,
                      doing=f"{pkg.root} is not in a git repository, and a registry pins a"
                            f" git commit"))
    folder = pkg.root.resolve().relative_to(top.resolve()).as_posix()
    folder = "" if folder == "." else folder
    if git_ok("status", "--porcelain", "--", ".", cwd=pkg.root, doing="cannot read the package's git status"):
        raise CongoError(f"{name} has changes that are not committed; commit and push them,"
                         f" then publish")
    commit = git_ok("rev-parse", "HEAD", cwd=pkg.root, doing="cannot read the package's commit")
    if not git_ok("branch", "--remotes", "--contains", commit, cwd=pkg.root,
                  doing="cannot tell whether the commit is pushed"):
        raise CongoError(f"commit {commit[:10]} of {name} is on no remote branch: push it, so"
                         f" that others can fetch it, then publish")
    origin = git("remote", "get-url", "origin", cwd=pkg.root)
    if origin.returncode != 0:
        raise CongoError(f"the repository of {name} has no remote 'origin' to record as"
                         f" where its source is")
    index = Index(indexes[0])
    index.refresh()
    file = index.dir / f"{name}.toml"
    text = index_entry_text(name, origin.stdout.strip(), commit, folder)
    file.write_bytes(text.encode("utf-8"))
    doing = f"cannot publish {name} to {index.url}"
    git_ok("add", file.name, cwd=index.dir, doing=doing)
    # git, not a byte compare, says whether the entry changed: a checkout may have
    # written the file with its own line ends
    if not git_ok("status", "--porcelain", "--", file.name, cwd=index.dir, doing=doing):
        say("Unchanged", f"{name} is already at {commit[:10]} in {index.url}")
        return 0
    git_ok("commit", "--quiet", "-m", f"Publish {name} at {commit[:10]}", cwd=index.dir, doing=doing)
    git_ok("push", "--quiet", "origin", "HEAD", cwd=index.dir,
           doing=f"{doing} (if someone published meanwhile, publish again)")
    say("Published", f"{name} at {commit[:10]} to {index.url}")
    return 0


# ---------------------------------------------------------------------------
# congo update
# ---------------------------------------------------------------------------
#
# An installed Cone (what install.ps1 and install.sh put on a machine) replaces
# itself with the newest release. The site's latest.json, which
# `tools/release/release.py stage` writes, names that release's commit and each
# system's archive with its SHA-256. The release is unpacked beside the install
# and moved into its place only once it is whole and verified, so PATH and the
# links into it need no change, and nothing is written but the install and:
#
#     <install>.previous/   the install an update replaced, for --rollback
#     <install>.update/     the download and unpacking, gone when the run ends
#     <install>.rollback/   Windows: the middle step of a rollback
#     <install>.lock        an empty file, locked while an install is being changed
#
# After a swap this Python's own library is no longer at its old paths (on
# Windows it is inside the install), so nothing may be first imported then.

UPDATE_SITE = "https://cone.jondgoodwin.com"
UPDATE_LATEST = "latest.json"


# A commit's time as VERSION and latest.json write it; as text these sort by time
COMMIT_TIME = r"\d{4}-\d\d-\d\d \d\d:\d\d:\d\d UTC"


def installed_release(root: Path) -> tuple[str, str, str] | None:
    """(commit, platform, commit time) from the VERSION a release's archive
    carries; None where `root` has none (a checkout of the repository, say)."""
    try:
        text = (root / "VERSION").read_text(encoding="utf-8")
    except (OSError, UnicodeError):
        return None
    commit = re.match(r"Cone, commit ([0-9a-f]{40})\n", text)
    platform = re.search(r"^platform (\S+)$", text, re.MULTILINE)
    when = re.search(rf"^commit time ({COMMIT_TIME})$", text, re.MULTILINE)
    return (commit[1], platform[1], when[1]) if commit and platform and when else None


def this_install() -> tuple[Path, str, str, str]:
    """The install this Congo runs from (it lives at <install>/tools/congo/), with
    its commit, platform and commit time."""
    found = installed_release(REPO)
    if found is None or not (REPO / "bin" / f"conec{EXE_EXT}").is_file():
        raise CongoError(f"{REPO} is not an installed Cone (no release's VERSION and bin/conec),"
                         f" so there is nothing to update: a checkout of the repository is"
                         f" updated with git")
    return (REPO, *found)


def update_site() -> str:
    """Where releases are read from: the Cone site, else what CONE_UPDATE_URL
    names (an https:// or file:// URL, or a folder)."""
    site = os.environ.get("CONE_UPDATE_URL") or UPDATE_SITE
    if "://" in site and not site.startswith(("https://", "file://")):
        raise CongoError(f"CONE_UPDATE_URL is {site}: an update is read from an https:// or"
                         f" file:// URL, or a folder")
    return site


@contextlib.contextmanager
def site_file(site: str, name: str):
    """The file `name` of the site, open for reading."""
    import http.client
    import urllib.request
    where = f"{site.rstrip('/')}/{name}" if "://" in site else str(Path(site) / name)
    try:
        if "://" in site:
            with urllib.request.urlopen(where, timeout=60) as response:
                if site.startswith("https://") and not response.geturl().startswith("https://"):
                    raise CongoError(f"{where} redirects away from https: not followed")
                yield response
        else:
            with open(where, "rb") as handle:
                yield handle
    except (OSError, http.client.HTTPException) as exc:
        raise CongoError(f"cannot fetch {where}: {exc}; nothing was changed") from None


def read_latest(site: str) -> tuple[str, str, dict[str, tuple[str, str]]]:
    """The newest release: its commit, that commit's time, and each platform's
    (archive name, SHA-256)."""
    with site_file(site, UPDATE_LATEST) as stream:
        data = stream.read(1 << 20)
    try:
        latest = json.loads(data)
        commit = latest["commit"]
        when = latest["commit_time"]
        archives = {platform: (entry["file"], entry["sha256"].lower())
                    for platform, entry in latest["archives"].items()}
        good = re.fullmatch(r"[0-9a-f]{40}", commit) and re.fullmatch(COMMIT_TIME, when) and all(
            re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9._-]*(\.zip|\.tar\.gz)", file)
            and re.fullmatch(r"[0-9a-f]{64}", digest)
            for file, digest in archives.values())
    except (ValueError, KeyError, TypeError, AttributeError):
        good = False
    if not good:
        raise CongoError(f"{UPDATE_LATEST} of {site} does not name a release as this Congo reads"
                         f" it: run the install command again ({UPDATE_SITE}/download.html)")
    return commit, when, archives


def older_release(latest: str, latest_time: str, commit: str, commit_time: str) -> str | None:
    """Why the site's release is not taken, where it is older than the installed
    one; None where it is not older."""
    if latest == commit or latest_time >= commit_time:
        return None
    return (f"the site's newest release, {latest[:8]} of {latest_time}, is older than the installed"
            f" {commit[:8]} of {commit_time}")


def beside(root: Path, suffix: str) -> Path:
    return root.with_name(root.name + suffix)


def discard(folder: Path) -> None:
    """Delete a folder of an update's own, if it is there. What cannot be deleted
    now is left for the next run."""
    if folder.exists():
        try:
            remove_tree(folder)
        except OSError:
            pass


@contextlib.contextmanager
def update_lock(root: Path):
    """One run at a time changes an install. The system drops the lock with the
    process, however it ends."""
    try:
        handle = open(beside(root, ".lock"), "ab")
    except OSError as exc:
        raise CongoError(f"cannot write beside the install ({exc}); nothing was changed") from None
    with handle:
        try:
            if IS_WINDOWS:
                import msvcrt
                handle.seek(0)
                msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            raise CongoError("another congo update is changing this install") from None
        yield


def rename_folder(source: Path, target: Path) -> None:
    """os.rename, tried for a few seconds on Windows, where a virus scanner can
    hold files just written."""
    attempts = 10 if IS_WINDOWS else 1
    for attempt in range(attempts):
        try:
            os.rename(source, target)
            return
        except PermissionError:
            if attempt == attempts - 1:
                raise
            time.sleep(0.3)


def exchange_folders(first: Path, second: Path) -> bool:
    """Swap two folders' names in one step, Linux's renameat2(RENAME_EXCHANGE);
    False where the system or the file system has no such step."""
    if not sys.platform.startswith("linux"):
        return False
    import ctypes
    try:
        renameat2 = ctypes.CDLL(None, use_errno=True).renameat2
    except (OSError, AttributeError):
        return False
    at_fdcwd, rename_exchange = -100, 2
    if renameat2(at_fdcwd, os.fsencode(first), at_fdcwd, os.fsencode(second), rename_exchange) == 0:
        return True
    error = ctypes.get_errno()
    if error in (errno.ENOSYS, errno.EINVAL, errno.EOPNOTSUPP):
        return False
    raise OSError(error, os.strerror(error), str(first), None, str(second))


def swap_folders(new: Path, root: Path, keep: Path) -> None:
    """Put the folder `new` at `root`, leaving what was at `root` at `keep` (which
    may be `new` itself: a rollback). Where it fails, `root` is as it was.

    Linux exchanges the two in one step, so `root` is never missing. Windows has
    no such step: `root` is renamed away and `new` renamed to it, two renames.
    Windows renames a folder whose programs are running (this Python, a conec),
    and refuses one that is some process's current folder or holds an open file."""
    if Path.cwd().is_relative_to(root):
        os.chdir(root.parent)
    interrupt = signal.signal(signal.SIGINT, signal.SIG_IGN)
    try:
        if exchange_folders(new, root):
            if new != keep:
                try:
                    rename_folder(new, keep)
                except OSError:
                    exchange_folders(new, root)
                    raise
            return
        aside = keep if keep != new else beside(root, ".rollback")
        rename_folder(root, aside)
        try:
            rename_folder(new, root)
        except OSError as exc:
            try:
                rename_folder(aside, root)
            except OSError:
                raise CongoError(f"{exc}; the install is now at {aside}: rename it to"
                                 f" {root}") from None
            raise
        if aside != keep:
            rename_folder(aside, keep)
    finally:
        signal.signal(signal.SIGINT, interrupt)


def recover_update(root: Path) -> None:
    """Put right what a run that was killed left beside the install: the release
    kept for a rollback, if it was on its way, and the unfinished download."""
    previous = beside(root, ".previous")
    for left in (beside(root, ".rollback"), beside(root, ".update") / "replaced"):
        if installed_release(left) is not None:
            if not previous.exists():
                rename_folder(left, previous)
            else:
                discard(left)
    discard(beside(root, ".update"))


def fetch_release(site: str, release: tuple[str, str, str], file: str, expected: str,
                  staging: Path) -> Path:
    """Download the release's archive into `staging`, verify it and unpack it,
    returning the folder that is to become the install. `release` is what its
    VERSION must say: (commit, platform, commit time)."""
    commit, platform, _ = release
    archive = staging / file
    digest = hashlib.sha256()
    say("Downloading", file)
    with site_file(site, f"downloads/{commit[:8]}/{file}") as stream, archive.open("wb") as out:
        while block := stream.read(1 << 20):
            digest.update(block)
            out.write(block)
    if digest.hexdigest() != expected:
        raise CongoError(f"{file} is not the release's file (SHA-256 {digest.hexdigest()},"
                         f" expected {expected}); nothing was changed")
    say("Verified", "SHA-256")
    say("Unpacking", file)
    unpacked = staging / "unpacked"
    if file.endswith(".zip"):
        import zipfile
        with zipfile.ZipFile(archive) as zf:
            zf.extractall(unpacked)
    else:
        import tarfile
        with tarfile.open(archive) as tar:
            # Python 3.11.4 and later have the filter
            checked = {"filter": "data"} if hasattr(tarfile, "data_filter") else {}
            tar.extractall(unpacked, **checked)
    new = unpacked / "cone"
    needed = [f"bin/conec{EXE_EXT}", "bin/congo.cmd" if IS_WINDOWS else "bin/congo",
              "tools/congo/congo.py"] + (["python/python.exe"] if IS_WINDOWS else [])
    if installed_release(new) != release or not all((new / n).is_file() for n in needed):
        raise CongoError(f"{file} does not hold the {platform} release {commit[:8]};"
                         f" nothing was changed")
    return new


def update_install(root: Path) -> int:
    site = update_site()
    if os.environ.get("CONE_UPDATE_URL"):
        # said before anything is read, so an update from elsewhere is never silent
        say("Using", f"{site} (CONE_UPDATE_URL)")
    with update_lock(root):
        recover_update(root)
        _, commit, platform, commit_time = this_install()
        latest, latest_time, archives = read_latest(site)
        if latest == commit:
            say("Up to date", f"Cone {commit[:8]} is the newest release")
            return 0
        older = older_release(latest, latest_time, commit, commit_time)
        if older:
            raise CongoError(f"{older}: not installed (congo update --rollback goes back to the"
                             f" release the last update replaced); nothing was changed")
        if platform not in archives:
            raise CongoError(f"the newest release, {latest[:8]}, has no download for {platform};"
                             f" nothing was changed")
        previous = beside(root, ".previous")
        if previous.exists() and installed_release(previous) is None:
            raise CongoError(f"the install an update replaces is kept at {previous}, and what is"
                             f" there is not a Cone install: move it away; nothing was changed")
        file, expected = archives[platform]
        staging = beside(root, ".update")
        replaced = staging / "replaced"   # the release before last, until the swap is made
        try:
            staging.mkdir()
            new = fetch_release(site, (latest, platform, latest_time), file, expected, staging)
            if previous.exists():
                rename_folder(previous, replaced)
            try:
                swap_folders(new, root, previous)
            except BaseException:
                if replaced.exists() and not previous.exists():
                    rename_folder(replaced, previous)
                raise
        except CongoError:
            raise
        except PermissionError as exc:
            raise CongoError(f"cannot replace {root}: {exc}. Something may be using it (a terminal"
                             f" whose current folder is inside it, or a file of it open in another"
                             f" program): close it and run congo update again. The install is"
                             f" unchanged") from None
        # a full disk is an OSError; a damaged archive raises what its format's module does
        except Exception as exc:
            raise CongoError(f"the update failed: {exc}. The install in {root} is"
                             f" unchanged") from None
        finally:
            discard(staging)
    say("Updated", f"Cone {commit[:8]} to {latest[:8]} (congo update --rollback goes back)")
    return 0


def rollback_install(root: Path) -> int:
    with update_lock(root):
        recover_update(root)
        commit = this_install()[1]
        previous = beside(root, ".previous")
        found = installed_release(previous)
        if found is None or not (previous / "bin" / f"conec{EXE_EXT}").is_file():
            raise CongoError(f"nothing to roll back to: {previous} holds no earlier install"
                             f" (congo update keeps the one it replaces there)")
        try:
            swap_folders(previous, root, previous)
        except OSError as exc:
            raise CongoError(f"cannot roll back: {exc}. Something may be using {root}: close it"
                             f" and try again") from None
    say("Rolled back", f"Cone {commit[:8]} to {found[0][:8]} (congo update --rollback again"
                       f" returns to {commit[:8]})")
    return 0


def cmd_update(args: argparse.Namespace) -> int:
    root, commit, platform, commit_time = this_install()
    if args.rollback:
        return rollback_install(root)
    if not args.check:
        return update_install(root)
    site = update_site()
    latest, latest_time, archives = read_latest(site)
    say("Installed", f"Cone {commit[:8]} of {commit_time}, in {root}")
    say("Newest", f"Cone {latest[:8]} of {latest_time}, at {site}")
    older = older_release(latest, latest_time, commit, commit_time)
    if latest == commit:
        say("Up to date", "")
    elif older:
        say("Note", f"{older}: congo update does not install it")
    elif platform not in archives:
        say("Note", f"the newest release has no download for {platform}")
    else:
        say("Available", "congo update installs it")
    return 0


# ---------------------------------------------------------------------------
# congo test
# ---------------------------------------------------------------------------
#
# The first phase of package testing, and deliberately thin [Jon 26 Sep]: each
# program in a package's tests/ folder is built as a program that imports the
# package by name, as any user's program does -- the package compiled on its
# own, the test compiled against the include file that compile generated, the
# two linked -- then run, its output and exit status compared with the expected
# files beside it. Every program in examples/ is built. Nothing here decides how
# tests are scaffolded, mocked or asserted, or whether one may reach a private
# name: a test sees what any importer sees.

TESTS = "tests"
EXAMPLES = "examples"
TEST_TIMEOUT = 180    # seconds a test program may run before it fails
SKIP_STATUS = 77      # the status a test exits with when it ran no checks (testing.skip), automake's


@dataclass
class Tally:
    passed: int = 0
    failed: int = 0
    tests_built: int = 0  # --no-run: tests built, not run
    skipped: int = 0     # debug-only tests, not built or run in a release test
    unrun: list[str] = field(default_factory=list)  # why each test that skipped itself ran no checks
    built: int = 0
    unbuilt: int = 0
    absent: list[str] = field(default_factory=list)  # why each example skipped was not built
    broken: int = 0       # packages that did not build, so nothing of theirs ran
    failures: list[str] = field(default_factory=list)

    def add(self, other: "Tally") -> None:
        self.passed += other.passed
        self.failed += other.failed
        self.tests_built += other.tests_built
        self.skipped += other.skipped
        self.unrun += other.unrun
        self.built += other.built
        self.unbuilt += other.unbuilt
        self.absent += other.absent
        self.broken += other.broken
        self.failures += other.failures

    def ok(self) -> bool:
        return not self.failed and not self.unbuilt and not self.broken

    def summary(self) -> str:
        def count(n: int, word: str) -> str:
            return f"{n} {word}{'' if n == 1 else 's'}"
        if NO_RUN[0]:
            text = (f"{count(self.tests_built + self.failed + self.skipped + len(self.unrun), 'test')}:"
                    f" {self.tests_built} built, {self.failed} failed to build")
        else:
            text = (f"{count(self.passed + self.failed + self.skipped + len(self.unrun), 'test')}:"
                    f" {self.passed} passed, {self.failed} failed")
        # Said only where a test was skipped, so a report without one reads
        # as it always has
        if self.skipped:
            text += f", {self.skipped} skipped (debug only)"
        if self.unrun:
            # Each reason once, in the order first met
            text += f", {len(self.unrun)} skipped ({'; '.join(dict.fromkeys(self.unrun))})"
        text += (f"; {count(self.built + self.unbuilt + len(self.absent), 'example')}:"
                 f" {self.built} built, {self.unbuilt} failed to build")
        if self.absent:
            text += f", {len(self.absent)} skipped ({'; '.join(dict.fromkeys(self.absent))})"
        if self.broken:
            text += f"; {count(self.broken, 'package')} did not build"
        if NO_RUN[0]:
            text += "; nothing ran (--no-run)"
        return text


def normalized_lines(text: str) -> list[str]:
    """Output as it is compared: line ends made '\\n' (git may check an expected
    file out with CRLF), and trailing blank lines dropped, as the compiler's
    suite compares a run's output."""
    lines = text.replace("\r\n", "\n").replace("\r", "\n").split("\n")
    while lines and not lines[-1].strip():
        lines.pop()
    return lines


SOURCE_LINE_RX = re.compile(r"\b([\w.-]+\.(?:cone|c|h|cpp|rs)):\d+(?::\d+)?")


def without_foreign_lines(lines: list[str], tests_dir: Path) -> list[str]:
    """Stderr as a ``.err`` file is compared: the ``:LINE`` (and ``:COLUMN``) after
    a source file's name is dropped, unless that file is one of the test's own, a
    ``.cone`` file under its ``tests`` folder. A panic inside the package or core
    names a line of a file the test does not own, which an edit above it moves for
    no change of behaviour; the file name and the message stay compared exactly,
    and a line in the test's own file stays pinned, since the test is there to
    say where the panic is reported."""
    own = {f.name for f in tests_dir.rglob("*.cone")}

    def drop(m: re.Match) -> str:
        return m.group(0) if m.group(1) in own else m.group(1)
    return [SOURCE_LINE_RX.sub(drop, line) for line in lines]


def expectation_file(program: Path, suffix: str) -> Path:
    """The file a test's stdout (``.out``) or stderr (``.err``) is compared with
    on this host: ``tests/<name>.out`` unless the test has a file of its own for
    this host, ``tests/<name>.<host>.out`` (``windows``, ``linux`` or ``macos``),
    which is for the one thing the OS makes differ where the program cannot print
    the same on all. The same rule as the compiler suite's (test/run.py)."""
    own = program.with_suffix(f".{HOST_OS}{suffix}")
    return own if own.exists() else program.with_suffix(suffix)


def expected_exit(program: Path) -> int:
    """tests/<name>.exit holds the exit status the program must end with, where
    it is not 0: one integer, as the compiler suite's 'program_exit' is. A file
    is written on Windows, so its number for a panic, the fail-fast status
    3221226505, is read off Windows as the status abort ends a process with there,
    killed by SIGABRT (-6), as the compiler suite's ABORT_STATUS is."""
    path = program.with_suffix(".exit")
    if not path.is_file():
        return 0
    text = path.read_text(encoding="utf-8").strip()
    try:
        status = int(text)
        return -6 if status == 0xC0000409 and not IS_WINDOWS else status
    except ValueError:
        raise CongoError(f"{shown(path)} must hold one integer, the exit status the"
                         f" test ends with; it holds {text!r}") from None


def test_timeout(program: Path, default: int = TEST_TIMEOUT, what: str = "test") -> int:
    """tests/<name>.timeout holds the seconds this test may run, where it needs
    more than TEST_TIMEOUT: one positive whole number, as `.exit` holds one.
    A bench's bench/<name>.timeout is read the same way (default 600)."""
    path = program.with_suffix(".timeout")
    if not path.is_file():
        return default
    text = path.read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"[0-9]{1,6}", text) or int(text) == 0:
        raise CongoError(f"{shown(path)} must hold one positive whole number, the"
                         f" seconds the {what} may run; it holds {text!r}")
    return int(text)


def last_lines(text: str, count: int = 40) -> str:
    """The last `count` lines of text, with a line saying how many came before."""
    lines = text.rstrip("\n").split("\n")
    if len(lines) <= count:
        return "\n".join(lines)
    return "\n".join([f"({len(lines) - count} earlier lines left out)"] + lines[-count:])


def debug_only(program: Path) -> bool:
    """tests/<name>.debug, whatever it holds, marks a test debug-only: a test of
    a check made in a debug build alone (assertDebug, assertDebugMsg), which
    has nothing to say in a release build. A release test skips it."""
    return program.with_suffix(".debug").is_file()


def indent(text: str, pad: str = "        ") -> str:
    return "\n".join(pad + line for line in text.rstrip("\n").split("\n"))


def programs(folder: Path, name_filter: str | None) -> list[Path]:
    """The .cone programs directly in a tests/ or examples/ folder, by name,
    those whose name contains the filter where one is given."""
    if not folder.is_dir():
        return []
    found = sorted(p for p in folder.iterdir() if p.is_file() and p.suffix == ".cone")
    return [p for p in found if name_filter is None or name_filter in p.stem]


def build_program(session: Session, file: Path, into: Path, owner: Package | None = None) -> Path:
    """A test or example program, built as a lone file of its own that imports
    the package by name: its imports resolved through the session's registry,
    where the package under test is found first; the packages it imports
    compiled into the package's build folder (once each, most already there),
    and the program itself into a folder of its own, then linked."""
    pkg = lone_package(file)
    restore(pkg, session.registry)
    order = build_order(pkg, session.registry)
    objs = session.compile(order, pkg, top_out=into, announce=False)
    exe = into / f"{pkg.name}{EXE_EXT}"
    session.link(order, objs, exe, announce=False, cnmalloc=cnmalloc_wanted(owner, file.stem))
    return exe


class Debuggee:
    """Windows only: a test program run as Congo's debuggee, so that its crash
    ends here rather than in Windows Error Reporting (test/run.py's Debuggee,
    the same).

    A panic ends through the C library's 'abort', a fail-fast on Windows, and
    Windows hands every fail-fast (and every other crash) to WER, which holds
    the dying process, and its executable locked, while it collects a report.
    WER is one service for the whole machine: forty panics at once took up to
    1.5s each to exit, and a hundred and fifty up to 18s. Neither a job
    object's DIE_ON_UNHANDLED_EXCEPTION nor SetErrorMode keeps a fail-fast
    out of WER; a debugger does. A crash reaches the debugger as a
    second-chance exception before WER, and Congo ends the process there,
    with the exception's own code, which is the exit status Windows would
    have given it: 3221226505 (0xC0000409) for a panic. Everything else is
    passed on as no debugger would have seen it: first-chance exceptions to
    the program's handlers, the loader's breakpoint aside. And the program
    gets the heap it would have had: started under a debugger, Windows gives
    a process its checking debug heap unless _NO_DEBUG_HEAP is set.

    The thread that started the process is the one that must wait for its
    debug events, which 'pump' does; until it does, the program is stopped.
    """

    DEBUG_ONLY_THIS_PROCESS = 0x2
    ENVIRONMENT = {"_NO_DEBUG_HEAP": "1"}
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
        # Called as on_crash(code, thread id, event words) at a second-chance
        # exception, with the process still whole, before it is ended
        self.on_crash = None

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
                else:
                    if self.on_crash is not None:
                        self.on_crash(code, ev.tid, list(ev.u))
                    if not k.TerminateProcess(int(self.process._handle), code):
                        status = self.DBG_EXCEPTION_NOT_HANDLED
            elif ev.code in (self.CREATE_PROCESS_DEBUG_EVENT, self.LOAD_DLL_DEBUG_EVENT):
                if ev.u[0]:
                    k.CloseHandle(ev.u[0])               # the image's file, the debugger's to close
            elif ev.code == self.EXIT_PROCESS_DEBUG_EVENT:
                self.exited = True
            k.ContinueDebugEvent(ev.pid, ev.tid, status)
        return self.exited


def hang_head(repo: Path) -> str:
    """The short head of the repository a hung test ran from, or 'unknown'."""
    try:
        out = subprocess.run(["git", "rev-parse", "--short=8", "HEAD"], cwd=repo,
                             capture_output=True, text=True, timeout=20)
        return (out.stdout.strip() or "unknown") if out.returncode == 0 else "unknown"
    except Exception:
        return "unknown"


def capture_hang(pid: int, label: str, repo: Path) -> None:
    """With CONE_HANG_DIR set, save what a test about to be stopped for its
    time was doing: a minidump and a thread list on Windows, gdb's stacks (else
    /proc's) on Linux, sample's on macOS, in files named <label>-<head>-<time>. Whatever goes
    wrong here is one line on stderr: it never changes the verdict or holds
    up the stop. Unset, it does nothing."""
    folder = os.environ.get("CONE_HANG_DIR")
    if not folder:
        return
    try:
        dest = Path(folder)
        dest.mkdir(parents=True, exist_ok=True)
        safe = re.sub(r"[^A-Za-z0-9_.-]+", "_", label)
        base = f"{safe}-{hang_head(repo)}-{time.strftime('%Y%m%d-%H%M%S')}"
        notes = [f"process {pid}", f"label {label}", f"repo {repo}"]
        if IS_WINDOWS:
            notes += hang_windows(pid, dest / (base + ".dmp"))
        elif HOST_OS == "macos":
            notes += hang_macos(pid)
        else:
            notes += hang_linux(pid)
        (dest / (base + ".txt")).write_text("\n".join(notes) + "\n", encoding="utf-8")
        print(f"congo: hang captured to {dest / base}.*", file=sys.stderr, flush=True)
    except Exception as exc:
        print(f"congo: hang capture failed: {exc}", file=sys.stderr, flush=True)


def hang_windows(pid: int, dump: Path, stacks: bool = True) -> list[str]:
    """Write a full-memory minidump of the process and list its threads (id,
    start time), then (stacks) each thread's stack with symbols, by dbghelp
    from the program's .pdb, as text in the record: no debugger is needed to
    read which thread waits where. The stacks come after the dump, because
    reading them suspends the threads; if they cannot be read, the record
    says so and the dump is as before."""
    import ctypes
    from ctypes import wintypes
    bad = ctypes.c_void_p(-1).value
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.OpenProcess.restype = wintypes.HANDLE
    k.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    k.OpenThread.restype = wintypes.HANDLE
    k.OpenThread.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    k.CreateFileW.restype = wintypes.HANDLE
    k.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                              wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    k.CloseHandle.argtypes = [wintypes.HANDLE]
    k.GetThreadTimes.argtypes = [wintypes.HANDLE] + [ctypes.c_void_p] * 4
    k.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    k.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    k.Thread32First.argtypes = k.Thread32Next.argtypes = [wintypes.HANDLE, ctypes.c_void_p]

    class THREADENTRY32(ctypes.Structure):
        _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD),
                    ("th32ThreadID", wintypes.DWORD), ("th32OwnerProcessID", wintypes.DWORD),
                    ("tpBasePri", wintypes.LONG), ("tpDeltaPri", wintypes.LONG),
                    ("dwFlags", wintypes.DWORD)]

    lines: list[str] = []
    threads: list[int] = []
    snap = k.CreateToolhelp32Snapshot(0x4, 0)             # TH32CS_SNAPTHREAD
    if snap not in (None, bad):
        entry = THREADENTRY32()
        entry.dwSize = ctypes.sizeof(entry)
        more = k.Thread32First(snap, ctypes.byref(entry))
        while more:
            if entry.th32OwnerProcessID == pid:
                threads.append(entry.th32ThreadID)
            more = k.Thread32Next(snap, ctypes.byref(entry))
        k.CloseHandle(snap)
    lines.append(f"threads {len(threads)}")
    for tid in threads:
        started = "unreadable"
        h = k.OpenThread(0x0800, False, tid)               # THREAD_QUERY_LIMITED_INFORMATION
        if h:
            t = [wintypes.FILETIME() for _ in range(4)]
            if k.GetThreadTimes(h, *[ctypes.byref(x) for x in t]):
                ticks = t[0].dwHighDateTime << 32 | t[0].dwLowDateTime
                started = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(ticks / 1e7 - 11644473600))
            k.CloseHandle(h)
        lines.append(f"thread {tid} started {started}")
    process = k.OpenProcess(0x1F0FFF, False, pid)           # PROCESS_ALL_ACCESS
    if not process:
        lines.append(f"minidump: OpenProcess failed ({ctypes.get_last_error()})")
        return lines
    try:
        out = k.CreateFileW(str(dump), 0x40000000, 0, None, 2, 0x80, None)  # GENERIC_WRITE, CREATE_ALWAYS
        if out in (None, bad):
            lines.append(f"minidump: cannot create {dump} ({ctypes.get_last_error()})")
            return lines
        try:
            dbghelp = ctypes.WinDLL("dbghelp", use_last_error=True)
            dbghelp.MiniDumpWriteDump.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.HANDLE,
                                                  wintypes.DWORD, wintypes.LPVOID, wintypes.LPVOID,
                                                  wintypes.LPVOID]
            # MiniDumpWithFullMemory | WithHandleData | WithFullMemoryInfo | WithThreadInfo
            kind = 0x2 | 0x4 | 0x800 | 0x1000
            ok = dbghelp.MiniDumpWriteDump(process, pid, out, kind, None, None, None)
            lines.append("minidump: written" if ok else
                         f"minidump: MiniDumpWriteDump failed ({ctypes.get_last_error()})")
        finally:
            k.CloseHandle(out)
        if stacks:
            try:
                lines += CrashStacks.write_hang(int(process))
            except Exception as exc:
                lines.append(f"stacks failed: {exc!r}")
    finally:
        k.CloseHandle(process)
    return lines


def hang_macos(pid: int) -> list[str]:
    """Every thread's stack, by macOS's own 'sample' over one second."""
    out = subprocess.run(["/usr/bin/sample", str(pid), "1", "-file", "/dev/stdout"],
                         capture_output=True, text=True, timeout=60)
    return ["sample:", out.stdout, out.stderr]


def hang_linux(pid: int) -> list[str]:
    """gdb's stack of every thread if gdb is here; else /proc's kernel stacks
    and wait channels, where they can be read."""
    if shutil.which("gdb"):
        out = subprocess.run(["gdb", "-p", str(pid), "-batch", "-ex", "thread apply all bt"],
                             capture_output=True, text=True, timeout=60)
        return ["gdb:", out.stdout, out.stderr]
    lines = ["gdb is not installed; /proc follows"]
    for t in sorted(Path(f"/proc/{pid}/task").iterdir(), key=lambda q: int(q.name)):
        lines.append(f"thread {t.name}")
        for part in ("comm", "wchan", "stat", "stack"):
            try:
                lines.append(f"  {part}: {(t / part).read_text().strip()}")
            except Exception as exc:
                lines.append(f"  {part}: unreadable ({exc.__class__.__name__})")
    return lines


class CrashStacks:
    """Windows only: what a test that has just hit a second-chance exception
    was doing, written as text: the exception's code, the faulting address as
    module+offset and function, and the stack of every thread with symbols, by
    dbghelp from the program's .pdb. The process is held stopped at the event
    while this runs, so every thread's context is as the crash left it."""

    _ready = False

    @classmethod
    def api(cls):
        if not cls._ready:
            import ctypes
            from ctypes import wintypes as w

            class Entry(ctypes.Structure):     # THREADENTRY32
                _fields_ = [("size", w.DWORD), ("usage", w.DWORD), ("tid", w.DWORD), ("pid", w.DWORD),
                            ("pri", w.LONG), ("delta", w.LONG), ("flags", w.DWORD)]

            class Addr(ctypes.Structure):      # ADDRESS64
                _fields_ = [("offset", ctypes.c_uint64), ("segment", w.WORD), ("mode", ctypes.c_int)]

            class KdHelp(ctypes.Structure):    # KDHELP64
                _fields_ = [("a", ctypes.c_uint64), ("b", w.DWORD * 4), ("c", ctypes.c_uint64 * 6),
                            ("d", ctypes.c_uint64 * 5)]

            class Frame(ctypes.Structure):     # STACKFRAME64
                _fields_ = [("pc", Addr), ("ret", Addr), ("frame", Addr), ("stack", Addr), ("store", Addr),
                            ("table", ctypes.c_void_p), ("params", ctypes.c_uint64 * 4), ("far", w.BOOL),
                            ("virtual", w.BOOL), ("reserved", ctypes.c_uint64 * 3), ("kd", KdHelp)]

            class Symbol(ctypes.Structure):    # SYMBOL_INFO with a 512-byte name
                _fields_ = [("size", w.ULONG), ("type", w.ULONG), ("reserved", ctypes.c_uint64 * 2),
                            ("index", w.ULONG), ("length", w.ULONG), ("base", ctypes.c_uint64),
                            ("flags", w.ULONG), ("value", ctypes.c_uint64), ("address", ctypes.c_uint64),
                            ("register", w.ULONG), ("scope", w.ULONG), ("tag", w.ULONG),
                            ("name_len", w.ULONG), ("max_name", w.ULONG), ("name", ctypes.c_char * 512)]

            class Line(ctypes.Structure):      # IMAGEHLP_LINE64
                _fields_ = [("size", w.DWORD), ("key", ctypes.c_void_p), ("line", w.DWORD),
                            ("file", ctypes.c_char_p), ("address", ctypes.c_uint64)]

            class Module(ctypes.Structure):    # IMAGEHLP_MODULE64 (leading fields)
                _fields_ = [("size", w.DWORD), ("base", ctypes.c_uint64), ("image_size", w.DWORD),
                            ("stamp", w.DWORD), ("checksum", w.DWORD), ("syms", w.DWORD),
                            ("sym_type", ctypes.c_int), ("name", ctypes.c_char * 32),
                            ("image", ctypes.c_char * 256), ("loaded", ctypes.c_char * 256)]

            k = ctypes.WinDLL("kernel32", use_last_error=True)
            d = ctypes.WinDLL("dbghelp", use_last_error=True)
            k.OpenThread.restype = w.HANDLE
            k.OpenThread.argtypes = [w.DWORD, w.BOOL, w.DWORD]
            k.GetThreadContext.argtypes = [w.HANDLE, ctypes.c_void_p]
            k.SuspendThread.argtypes = [w.HANDLE]
            k.CreateToolhelp32Snapshot.restype = w.HANDLE
            k.CreateToolhelp32Snapshot.argtypes = [w.DWORD, w.DWORD]
            k.Thread32First.argtypes = k.Thread32Next.argtypes = [w.HANDLE, ctypes.c_void_p]
            k.CloseHandle.argtypes = [w.HANDLE]
            k.GetProcessId.argtypes = [w.HANDLE]
            d.SymInitialize.argtypes = [w.HANDLE, ctypes.c_char_p, w.BOOL]
            d.SymCleanup.argtypes = [w.HANDLE]
            d.StackWalk64.argtypes = [w.DWORD, w.HANDLE, w.HANDLE, ctypes.POINTER(Frame), ctypes.c_void_p,
                                      ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
            d.SymFunctionTableAccess64.restype = ctypes.c_void_p
            d.SymFunctionTableAccess64.argtypes = [w.HANDLE, ctypes.c_uint64]
            d.SymGetModuleBase64.restype = ctypes.c_uint64
            d.SymGetModuleBase64.argtypes = [w.HANDLE, ctypes.c_uint64]
            d.SymFromAddr.argtypes = [w.HANDLE, ctypes.c_uint64, ctypes.POINTER(ctypes.c_uint64),
                                      ctypes.POINTER(Symbol)]
            d.SymGetLineFromAddr64.argtypes = [w.HANDLE, ctypes.c_uint64, ctypes.POINTER(w.DWORD),
                                               ctypes.POINTER(Line)]
            d.SymGetModuleInfo64.argtypes = [w.HANDLE, ctypes.c_uint64, ctypes.POINTER(Module)]
            cls.k, cls.d = k, d
            cls.Entry, cls.Frame, cls.Symbol, cls.Line, cls.Module = Entry, Frame, Symbol, Line, Module
            cls._ready = True
        return cls

    @classmethod
    def describe(cls, process_handle: int, pc: int) -> str:
        """'module+offset function+offset file:line' of an address, as far as
        the symbols reach."""
        import ctypes
        from ctypes import wintypes as w
        d, h = cls.d, ctypes.c_void_p(process_handle)
        mod = cls.Module()
        mod.size = ctypes.sizeof(mod)
        where = ""
        if d.SymGetModuleInfo64(h, pc, ctypes.byref(mod)):
            where = f"{mod.name.decode(errors='replace')}+{pc - mod.base:#x} "
        sym = cls.Symbol()
        sym.size, sym.max_name = 88, 512
        shift = ctypes.c_uint64()
        func = "(no symbol)"
        if d.SymFromAddr(h, pc, ctypes.byref(shift), ctypes.byref(sym)):
            func = sym.name.decode(errors="replace") + f"+{shift.value:#x}"
        line = cls.Line()
        line.size = ctypes.sizeof(line)
        into = w.DWORD()
        at = ""
        if d.SymGetLineFromAddr64(h, pc, ctypes.byref(into), ctypes.byref(line)):
            at = f"  {line.file.decode(errors='replace')}:{line.line}"
        return f"{where}{func}{at}"

    @classmethod
    def write(cls, process_handle: int, fault_tid: int, words, label: str) -> list[str]:
        """The record's text lines. words are the exception event's union:
        code and flags, the record's address, the faulting address, the count
        of parameters and the first two parameters."""
        import ctypes
        cls.api()
        k, d = cls.k, cls.d
        pid = k.GetProcessId(process_handle)
        code, address = words[0] & 0xFFFFFFFF, words[2]
        lines = [f"exception code {code:#x}, thread {fault_tid}, parameters {words[3]}"]
        if code == 0xC0000005 and words[3] >= 2:
            kind = {0: "read", 1: "write", 8: "execute"}.get(words[4], f"kind {words[4]}")
            lines.append(f"access violation: {kind} of address {words[5]:#x}")
        h = ctypes.c_void_p(process_handle)
        d.SymSetOptions(0x2 | 0x10 | 0x4)     # UNDNAME, DEFERRED_LOADS, LOAD_LINES
        started = d.SymInitialize(h, None, True)
        lines.append(f"symbols loaded: {bool(started)}")
        lines.append(f"fault address {address:#x}: {cls.describe(process_handle, address)}")
        snap = k.CreateToolhelp32Snapshot(0x4, 0)
        tids: list[int] = []
        entry = cls.Entry()
        entry.size = ctypes.sizeof(entry)
        more = k.Thread32First(snap, ctypes.byref(entry))
        while more:
            if entry.pid == pid:
                tids.append(entry.tid)
            more = k.Thread32Next(snap, ctypes.byref(entry))
        k.CloseHandle(snap)
        tids.sort(key=lambda t: t != fault_tid)
        for tid in tids:
            th = k.OpenThread(0x1F03FF, False, tid)
            if not th:
                lines.append(f"thread {tid}: cannot be opened")
                continue
            try:
                lines += cls.walk(process_handle, th, tid, tid == fault_tid)
            finally:
                k.CloseHandle(th)
        d.SymCleanup(h)
        return lines

    @classmethod
    def write_hang(cls, process_handle: int) -> list[str]:
        """A hung process's threads, each stack with symbols, none faulting.
        Each thread is suspended as it is read; the caller ends the process."""
        import ctypes
        cls.api()
        k, d = cls.k, cls.d
        pid = k.GetProcessId(process_handle)
        h = ctypes.c_void_p(process_handle)
        d.SymSetOptions(0x2 | 0x10 | 0x4)     # UNDNAME, DEFERRED_LOADS, LOAD_LINES
        lines = [f"symbols loaded: {bool(d.SymInitialize(h, None, True))}"]
        snap = k.CreateToolhelp32Snapshot(0x4, 0)
        tids: list[int] = []
        entry = cls.Entry()
        entry.size = ctypes.sizeof(entry)
        more = k.Thread32First(snap, ctypes.byref(entry))
        while more:
            if entry.pid == pid:
                tids.append(entry.tid)
            more = k.Thread32Next(snap, ctypes.byref(entry))
        k.CloseHandle(snap)
        for tid in tids:
            th = k.OpenThread(0x1F03FF, False, tid)
            if not th:
                lines.append(f"thread {tid}: cannot be opened")
                continue
            try:
                lines += cls.walk(process_handle, th, tid, False)
            finally:
                k.CloseHandle(th)
        d.SymCleanup(h)
        return lines

    @classmethod
    def walk(cls, process_handle: int, th, tid: int, faulting: bool) -> list[str]:
        import ctypes
        k, d = cls.k, cls.d
        h = ctypes.c_void_p(process_handle)
        buf = ctypes.create_string_buffer(1232 + 16)
        context = (ctypes.addressof(buf) + 15) & ~15
        ctypes.c_uint32.from_address(context + 48).value = 0x10001F      # CONTEXT_ALL, amd64
        if not faulting:
            k.SuspendThread(th)
        if not k.GetThreadContext(th, ctypes.c_void_p(context)):
            return [f"thread {tid}: GetThreadContext failed ({ctypes.get_last_error()})"]
        rsp, rbp, rip = (ctypes.c_uint64.from_address(context + off).value for off in (0x98, 0xA0, 0xF8))
        out = [f"--- thread {tid}{' (FAULTING)' if faulting else ''}: rip {rip:#x} rsp {rsp:#x}"]
        frame = cls.Frame()
        frame.pc.offset, frame.pc.mode = rip, 3
        frame.frame.offset, frame.frame.mode = rbp, 3
        frame.stack.offset, frame.stack.mode = rsp, 3
        for i in range(64):
            if not d.StackWalk64(0x8664, h, th, ctypes.byref(frame), ctypes.c_void_p(context), None,
                                 d.SymFunctionTableAccess64, d.SymGetModuleBase64, None):
                break
            pc = frame.pc.offset
            if pc == 0:
                break
            out.append(f"  #{i} {pc:#018x} {cls.describe(process_handle, pc)}")
        return out


def capture_crash(process, tid: int, words, label: str, repo: Path) -> str | None:
    """With CONE_HANG_DIR set, save what a test that has just crashed was
    doing, beside the hang dumps: <folder>/crash-<label>-<head>-<time>.txt (the
    exception, the fault's module, offset and function, every thread's stack
    with symbols) and a .dmp minidump. Windows only, at the debugger's
    second-chance event, where the process is still whole. Whatever goes wrong
    is one line on stderr: it never changes the verdict. Returns the .txt's
    path, or None when nothing was written."""
    folder = os.environ.get("CONE_HANG_DIR")
    if not folder:
        return None
    try:
        dest = Path(folder)
        dest.mkdir(parents=True, exist_ok=True)
        safe = re.sub(r"[^A-Za-z0-9_.-]+", "_", label)
        base = f"crash-{safe}-{hang_head(repo)}-{time.strftime('%Y%m%d-%H%M%S')}"
        notes = [f"process {process.pid}", f"label {label}", f"repo {repo}"]
        try:
            notes += CrashStacks.write(int(process._handle), tid, words, label)
        except Exception as exc:
            notes.append(f"stacks failed: {exc!r}")
        notes += hang_windows(process.pid, dest / (base + ".dmp"), stacks=False)
        text = dest / (base + ".txt")
        text.write_text("\n".join(notes) + "\n", encoding="utf-8")
        print(f"congo: crash captured to {dest / base}.*", file=sys.stderr, flush=True)
        return str(text)
    except Exception as exc:
        print(f"congo: crash capture failed: {exc}", file=sys.stderr, flush=True)
        return None


CRASH_SIGNALS = (-4, -6, -7, -8, -11)       # SIGILL, SIGABRT, SIGBUS, SIGFPE, SIGSEGV


def wants_crash_record(expected: int) -> bool:
    """Whether a crash of this test is to be recorded: CONE_HANG_DIR is set,
    and the test does not end in a crash on purpose (a panic test's .exit says
    so; a panic is a fail-fast, which is a crash to the debugger)."""
    if not os.environ.get("CONE_HANG_DIR"):
        return False
    return not (expected in CRASH_SIGNALS or (expected & 0xFFFFFFFF) >> 28 == 0xC)


def crash_core_command(exe: Path, expected: int) -> list[str]:
    """Linux: the command that runs a test so that a crash leaves a core
    where this user can read it: the shell lifts the core size limit and
    execs the test. Plain [exe] when no record is wanted."""
    if not wants_crash_record(expected):
        return [str(exe)]
    return ["/bin/sh", "-c", 'ulimit -c unlimited 2>/dev/null; exec "$0"', str(exe)]


def capture_crash_linux(exe: Path, cwd: Path, pid: int, code: int, label: str, repo: Path) -> str | None:
    """A test killed by a signal (SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE):
    the core of it is read, as the box allows without root, from where the
    kernel put it, and every thread's stack written beside the hang dumps as
    <folder>/crash-<label>-<head>-<time>.txt.
      - a file 'core' or 'core.<pid>' in the test's folder, or
      - Ubuntu's apport (core_pattern is a pipe to it): with 'unpackaged=true'
        under [main] in ~/.config/apport/settings it writes
        /var/crash/<path of exe with / as _>.<uid>.crash, which is taken (moved
        beside the record, as .crash) and unpacked with apport-unpack.
    The stacks are gdb's, else lldb's. With no core or no debugger the record
    says which is missing: what it holds then is the signal and the exe."""
    folder = os.environ.get("CONE_HANG_DIR")
    if not folder:
        return None
    try:
        dest = Path(folder)
        dest.mkdir(parents=True, exist_ok=True)
        safe = re.sub(r"[^A-Za-z0-9_.-]+", "_", label)
        base = f"crash-{safe}-{hang_head(repo)}-{time.strftime('%Y%m%d-%H%M%S')}"
        notes = [f"process {pid}", f"label {label}", f"repo {repo}", f"executable {exe}",
                 f"killed by signal {-code}"]
        core: Path | None = None
        work = Path(tempfile.mkdtemp(prefix="crashrec-"))
        try:
            for name in (f"core.{pid}", "core"):
                if (cwd / name).is_file():
                    core = cwd / name
                    break
            report = Path("/var/crash") / (str(exe).replace("/", "_") + f".{os.getuid()}.crash")
            if core is None:
                end = time.monotonic() + 10
                while not report.is_file() and time.monotonic() < end:
                    time.sleep(0.25)
                if report.is_file():
                    time.sleep(0.5)
                    kept = dest / (base + ".crash")
                    shutil.move(str(report), str(kept))
                    notes.append(f"apport report kept as {kept}")
                    if shutil.which("apport-unpack"):
                        done = subprocess.run(["apport-unpack", str(kept), str(work / "u")],
                                              capture_output=True, text=True, timeout=120)
                        if done.returncode == 0 and (work / "u" / "CoreDump").is_file():
                            core = work / "u" / "CoreDump"
                        else:
                            notes.append(f"apport-unpack failed: {done.stderr.strip()}")
                    else:
                        notes.append("apport-unpack is not installed: the .crash file holds the core")
                else:
                    notes.append("no core: none in the test's folder, and no apport report in /var/crash"
                                 " (apport needs 'unpackaged=true' under [main] in ~/.config/apport/settings)")
            if core is not None:
                notes += stacks_of_core(exe, core)
                if core.parent == cwd:
                    shutil.move(str(core), str(dest / (base + ".core")))
                    notes.append(f"core kept as {dest / (base + '.core')}")
        finally:
            shutil.rmtree(work, ignore_errors=True)
        text = dest / (base + ".txt")
        text.write_text("\n".join(notes) + "\n", encoding="utf-8")
        print(f"congo: crash captured to {dest / base}.*", file=sys.stderr, flush=True)
        return str(text)
    except Exception as exc:
        print(f"congo: crash capture failed: {exc}", file=sys.stderr, flush=True)
        return None


def stacks_of_core(exe: Path, core: Path) -> list[str]:
    """Every thread's stack from a core, by gdb or else lldb in batch mode."""
    if shutil.which("gdb"):
        done = subprocess.run(["gdb", "-batch", "-ex", "info signal", "-ex", "thread apply all bt",
                               str(exe), str(core)], capture_output=True, text=True, timeout=180)
        return ["gdb:", done.stdout, done.stderr]
    lldb = shutil.which("lldb") or shutil.which("lldb-23") or next(
        (str(p) for p in sorted(Path("/usr/bin").glob("lldb-[0-9]*"))), None)
    if lldb:
        done = subprocess.run([lldb, "-b", "-c", str(core), str(exe), "-o", "thread backtrace all"],
                              capture_output=True, text=True, timeout=180)
        return ["lldb:", done.stdout, done.stderr]
    return ["neither gdb nor lldb is installed: the core was not read"]


def run_program(exe: Path, cwd: Path, timeout: float, label: str = "",
                repo: Path | None = None, expected: int = 0) -> subprocess.CompletedProcess:
    """Run a test program with no input, what it writes captured, for at most
    timeout seconds: a returncode of None is one stopped for its time, with
    what it wrote until then. On Windows it runs as Congo's debuggee
    (Debuggee), so that a crash, a panic's above all, ends at once.

    With CONE_HANG_DIR set, a crash (Windows: a second-chance exception;
    Linux: SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE) that is not the status
    the test expects leaves a record beside the hang dumps (capture_crash,
    capture_crash_linux); the result's crash_record is its .txt, else None.
    Neither changes the status or the output."""
    if not IS_WINDOWS:
        proc = subprocess.Popen(crash_core_command(exe, expected), cwd=cwd, stdin=subprocess.DEVNULL,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                env=child_env())
        try:
            out, err = proc.communicate(timeout=timeout)
            done = subprocess.CompletedProcess([str(exe)], proc.returncode, out, err)
            done.crash_record = None
            if (proc.returncode in CRASH_SIGNALS and proc.returncode != expected
                    and wants_crash_record(expected)):
                done.crash_record = capture_crash_linux(exe, cwd, proc.pid, proc.returncode,
                                                        label or exe.stem, repo or cwd)
            elif proc.returncode in CRASH_SIGNALS and proc.returncode == expected:
                # A crash on purpose (a panic): where apport keeps reports of
                # unpackaged programs, this one is nobody's to read
                with contextlib.suppress(OSError):
                    (Path("/var/crash") / (str(exe).replace("/", "_") + f".{os.getuid()}.crash")).unlink()
            return done
        except subprocess.TimeoutExpired:
            capture_hang(proc.pid, label or exe.stem, repo or cwd)
            proc.kill()
            out, err = proc.communicate()
            done = subprocess.CompletedProcess([str(exe)], None, out or b"", err or b"")
            done.crash_record = None
            return done
    process = subprocess.Popen([str(exe)], cwd=cwd, stdin=subprocess.DEVNULL,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               env=dict(child_env(), **Debuggee.ENVIRONMENT),
                               creationflags=Debuggee.DEBUG_ONLY_THIS_PROCESS)
    debugger = Debuggee(process)
    record: list[str | None] = []
    if wants_crash_record(expected):
        def on_crash(code: int, tid: int, words: list[int]) -> None:
            if code != (expected & 0xFFFFFFFF):
                record.append(capture_crash(process, tid, words, label or exe.stem, repo or cwd))
        debugger.on_crash = on_crash
    # Its outputs are read on a thread of their own, both at once, while this
    # one, the debugger, waits for its events
    captured: list[bytes] = []
    reader = threading.Thread(target=lambda: captured.extend(process.communicate()))
    reader.start()
    deadline = time.monotonic() + timeout
    timed_out = False
    while not debugger.pump(0.05):
        if time.monotonic() > deadline:
            timed_out = True
            capture_hang(process.pid, label or exe.stem, repo or cwd)
            process.kill()
            # Once killed it ends at once, its last events aside
            stop = time.monotonic() + 10
            while not debugger.pump(0.05) and time.monotonic() < stop:
                pass
            break
    reader.join()
    code = None if timed_out else process.wait()
    stdout, stderr = captured if len(captured) == 2 else (b"", b"")
    done = subprocess.CompletedProcess([str(exe)], code, stdout, stderr)
    done.crash_record = record[0] if record else None
    return done


def run_test(session: Session, file: Path, bless: bool, pkg: Package | None = None) -> tuple[bool | None, str]:
    """Build, run and compare one test program: (passed, what to show)."""
    into = session.out / TESTS / file.stem
    try:
        exe = build_program(session, file, into, pkg)
    except MissingLibrary as exc:
        return None, exc.needs
    # Run in its own build folder, so a file it writes by a relative name
    # lands there and not in the package's source
    limit = test_timeout(file)
    ran = run_program(exe, into, limit,
                      f"{pkg.name}-{file.stem}" if pkg else file.stem,
                      pkg.root if pkg else None, expected_exit(file))
    if ran.returncode is None:
        # What it wrote to stderr says how far it got: a panic's line, say,
        # before an end that never came
        err = show_stderr(ran.stderr.decode("utf-8", errors="replace"), exe)
        return False, (f"timed out after {limit} seconds"
                       + (f"\nstderr:\n{indent(last_lines(err), '  ')}" if err.strip() else ""))
    # A program that could not start has nothing to compare, and this line is
    # how a person learns why (no dialog says so)
    not_started = dll_note(ran.returncode, exe)
    if not_started:
        return False, not_started.lstrip("\n")
    stdout = ran.stdout.decode("utf-8", errors="replace")
    shown_stderr = ran.stderr.decode("utf-8", errors="replace")
    # The backtrace a panic writes holds addresses, so what is compared is
    # stderr without it; what is shown has it named
    stderr = without_backtrace(shown_stderr)
    # A test that exits with SKIP_STATUS (testing.skip) ran no checks, so it is
    # neither passed nor failed, and nothing is compared or blessed: None, and
    # why, the last line it printed. A test whose .exit holds the status, a
    # test of skip itself, is compared as any other
    if ran.returncode == SKIP_STATUS and expected_exit(file) != SKIP_STATUS:
        said = normalized_lines(stdout)
        reason = said[-1].strip() if said else ""
        reason = reason.removeprefix("skipped:").strip()
        return None, reason or "no reason given"
    expected_path = expectation_file(file, ".out")
    if not expected_path.is_file():
        if not bless:
            return False, (f"no expected output, {shown(expected_path)}: write it by"
                           f" hand, or run 'congo test {file.stem} --bless' and check"
                           f" what it writes against the source")
        # Blessed only where there is nothing yet: an expected file is written
        # by hand, or blessed once and then checked by hand, and never rewritten
        # from a run, which would pin whatever the package does today
        expected_path.write_text("\n".join(normalized_lines(stdout)) + "\n",
                                 encoding="utf-8", newline="\n")
        note = f"blessed {shown(expected_path)}"
        if ran.returncode != 0:
            file.with_suffix(".exit").write_text(f"{ran.returncode}\n", encoding="utf-8",
                                                 newline="\n")
            note += f" and {shown(file.with_suffix('.exit'))} ({ran.returncode})"
        elif file.with_suffix(".exit").is_file():
            # The run ended with 0, so a .exit left from an earlier status would
            # fail the test just blessed
            file.with_suffix(".exit").unlink()
            note += f" and removed the stale {shown(file.with_suffix('.exit'))}"
        return True, note + ": check it by hand against the source"
    problems = []
    want = expected_exit(file)
    if ran.returncode != want:
        problems.append(f"exited {ran.returncode}, expected {want}")
    expected = normalized_lines(expected_path.read_text(encoding="utf-8"))
    actual = normalized_lines(stdout)
    if actual != expected:
        diff = difflib.unified_diff(expected, actual, fromfile=shown(expected_path),
                                    tofile="actual", lineterm="", n=2)
        problems.append("output differs:\n" + indent("\n".join(diff), "  "))
    # tests/<name>.err, written by hand, holds what the program must write to
    # stderr, where it writes there on purpose: a panic's line. Without one,
    # stderr is not compared
    err_path = expectation_file(file, ".err")
    err_checked = err_path.is_file()
    if err_checked:
        expected_err = without_foreign_lines(
            normalized_lines(err_path.read_text(encoding="utf-8")), file.parent)
        actual_err = without_foreign_lines(normalized_lines(stderr), file.parent)
        if actual_err != expected_err:
            diff = difflib.unified_diff(expected_err, actual_err, fromfile=shown(err_path),
                                        tofile="actual", lineterm="", n=2)
            problems.append("stderr differs:\n" + indent("\n".join(diff), "  "))
    # Said only with a failure: a record never changes a test's verdict
    if problems and ran.crash_record:
        problems.append(f"crash record: {ran.crash_record}")
    if problems and stderr.strip() and not err_checked:
        # A crashed test's stderr says how far it got, as a stopped test's does:
        # its last 40 lines
        shown_err = show_stderr(shown_stderr, exe)
        if ran.crash_record:
            shown_err = last_lines(shown_err)
        problems.append("stderr:\n" + indent(shown_err, "  "))
    if bless:
        # Said, not silent: --bless writes only what is missing
        kept = (f"kept the existing expected file {shown(expected_path)};"
                f" delete it to re-bless")
        return not problems, "\n".join([kept] + problems)
    return not problems, "\n".join(problems)


def clean_passed(folder: Path) -> None:
    """With --clean-passed, delete the build folder of a test or example that
    passed. What cannot be deleted is left: it never changes a result."""
    if CLEAN_PASSED[0]:
        shutil.rmtree(folder, ignore_errors=True)


def run_one_test(pkg: Package, session: Session, file: Path, mode: str, bless: bool,
                 tally: Tally) -> None:
    """Run one test and print and count its result."""
    # Not built or run, so nothing is blessed for it either
    if mode == "release" and debug_only(file):
        print(f"        test {file.stem} ... skipped (debug only)", flush=True)
        tally.skipped += 1
        return
    if NO_RUN[0]:
        # --no-run: built as a run builds it, never run
        try:
            build_program(session, file, session.out / TESTS / file.stem, pkg)
            passed, detail = True, ""
        except MissingLibrary as exc:
            print(f"        test {file.stem} ... skipped ({exc.needs})", flush=True)
            tally.unrun.append(exc.needs)
            return
        except CongoError as exc:
            passed, detail = False, str(exc)
        print(f"        test {file.stem} ... {'built' if passed else 'FAILED to build'}", flush=True)
        if detail:
            print(indent(detail), flush=True)
        if passed:
            clean_passed(session.out / TESTS / file.stem)
            tally.tests_built += 1
        else:
            tally.failed += 1
            tally.failures.append(f"{pkg.name}: test {file.stem}")
        return
    try:
        passed, detail = run_test(session, file, bless, pkg)
    except CongoError as exc:
        passed, detail = False, str(exc)
    if passed is None:
        print(f"        test {file.stem} ... skipped ({detail})", flush=True)
        tally.unrun.append(detail)
        return
    print(f"        test {file.stem} ... {'ok' if passed else 'FAILED'}", flush=True)
    if detail:
        print(indent(detail), flush=True)
    if passed:
        clean_passed(session.out / TESTS / file.stem)
        tally.passed += 1
    else:
        tally.failed += 1
        tally.failures.append(f"{pkg.name}: test {file.stem}")


def prepare_package(pkg: Package, mode: str, shared: Path | None,
                    tally: Tally) -> Session | None:
    """The build step of test_package: build the package, and return the session
    its tests and examples are built in; or None, with the failure counted in
    `tally`, where the package does not build."""
    say("Testing", f"{pkg.label()} ({pkg.root})")
    require_linker()
    # The package under test is found first, under its own name, so a test
    # imports this copy -- whether or not it is in a registry, and whatever
    # else a registry holds of that name
    registry = open_registry()
    registry.packages[pkg.name] = pkg
    session = Session(registry, build_folder(pkg, mode), mode, shared, pkg.key)
    try:
        build(pkg, mode, session)
    except CongoError as exc:
        print(f"error: {exc}", file=sys.stderr)
        tally.broken += 1
        tally.failures.append(f"{pkg.name}: the package does not build")
        say("Result", f"{pkg.name}: the package does not build")
        return None
    return session


def skip_for_host(pkg: Package) -> bool:
    """A package whose [package] os does not name the system Congo runs on is not
    tested here: its Result line says so, and it adds nothing to the counts, so a
    Windows-only package is listed as skipped on Linux, never as passed or failed."""
    if HOST_OS in pkg.os:
        return False
    say("Result", f"{pkg.name}: skipped, [package] os is {', '.join(pkg.os)} and this is {HOST_OS}")
    return True


def test_package(pkg: Package, mode: str, name_filter: str | None, bless: bool,
                 later: list | None = None, shared: Path | None = None) -> Tally:
    """Build the package, then run each test and build each example. A test the
    manifest marks quiet runs after the package's other tests and its examples;
    where `later` is a list, it is left there as (package, session, file) for the
    caller to run, alone, after every package's other tests. Where `shared` is a
    folder, every package of the build but this one is compiled there (Session.home)."""
    tally = Tally()
    if skip_for_host(pkg):
        return tally
    session = prepare_package(pkg, mode, shared, tally)
    if session is not None:
        run_package(pkg, session, mode, name_filter, bless, later, tally)
    return tally


def run_package(pkg: Package, session: Session, mode: str, name_filter: str | None,
                bless: bool, later: list | None, tally: Tally) -> None:
    """The run step of test_package: the package's tests and examples, in the
    session its build left."""
    tests = programs(pkg.root / TESTS, name_filter)
    examples = programs(pkg.root / EXAMPLES, name_filter)
    # Its kernels, where it has them, checked by the Vulkan SDK's validator
    # for Vulkan 1.3, counted as a test; where the SDK is not installed they
    # are only built, and that is said
    spv = session.spvs.get(pkg.name)
    if spv is not None and name_filter is None and not NO_RUN[0]:
        valid, said = validate_kernels(spv)
        if valid is None:
            print(f"     kernels {spv.name} ... built, not validated: spirv-val, the Vulkan"
                  f" SDK's, is not on PATH", flush=True)
        else:
            print(f"     kernels {spv.name} ... {'valid' if valid else 'FAILED'}", flush=True)
            if not valid:
                if said:
                    print(indent(said), flush=True)
                tally.failed += 1
                tally.failures.append(f"{pkg.name}: kernels {spv.name}")
            else:
                tally.passed += 1
    if not (pkg.root / TESTS).is_dir():
        say("Tests", f"none: {pkg.name} has no {TESTS} folder")
    elif pkg.output != "library" and tests:
        print(f"error: {pkg.name} is an executable package, and a test imports the"
              f" package it tests; only a library can be imported, so its tests"
              f" cannot run yet", file=sys.stderr)
        tally.failed += len(tests)
        tally.failures += [f"{pkg.name}: test {t.stem}" for t in tests]
        tests = []
    elif not tests and name_filter is None:
        say("Tests", f"none: {pkg.name}'s {TESTS} folder holds no .cone program")
    quiet = [f for f in tests if f.stem in pkg.quiet]
    if name_filter is None and (pkg.root / TESTS).is_dir():
        for q in pkg.quiet:
            if not (pkg.root / TESTS / f"{q}.cone").is_file():
                print(f"error: {pkg.name}: [package] quiet names '{q}', and {TESTS}/{q}.cone"
                      f" is not a test", file=sys.stderr)
                tally.failed += 1
                tally.failures.append(f"{pkg.name}: quiet test {q} does not exist")
    for file in tests:
        if file not in quiet:
            run_one_test(pkg, session, file, mode, bless, tally)
    if quiet and later is not None:
        print(f"        {len(quiet)} quiet test(s) run last, alone: "
              + ", ".join(f.stem for f in quiet), flush=True)
        later.extend((pkg, session, f, tally) for f in quiet)
    else:
        for file in quiet:
            run_one_test(pkg, session, file, mode, bless, tally)
    for file in examples:
        try:
            build_program(session, file, session.out / EXAMPLES / file.stem, pkg)
            passed, detail = True, ""
        except MissingLibrary as exc:
            print(f"     example {file.stem} ... skipped ({exc.needs})", flush=True)
            tally.absent.append(exc.needs)
            continue
        except CongoError as exc:
            passed, detail = False, str(exc)
        print(f"     example {file.stem} ... {'built' if passed else 'FAILED to build'}",
              flush=True)
        if detail:
            print(indent(detail), flush=True)
        if passed:
            clean_passed(session.out / EXAMPLES / file.stem)
            tally.built += 1
        else:
            tally.unbuilt += 1
            tally.failures.append(f"{pkg.name}: example {file.stem}")
    say("Result", f"{pkg.name}: {tally.summary()}")


def package_manifests(folder: Path) -> list[Path]:
    """The manifests of a folder of packages, a registry folder such as packages/."""
    return [sub / MANIFEST for sub in sorted(folder.iterdir(), key=lambda p: p.name)
            if (sub / MANIFEST).is_file()]


def shared_folder(folder: Path, mode: str) -> Path:
    """Where 'congo test' over a folder of packages builds the libraries its
    packages share, so that each is compiled once in the run and not once for
    every package: .congo-shared/ in the folder tested, so that two runs in
    different checkouts share nothing. The name holds the mode and a hash of
    everything that changes what a compile makes but is no part of a package:
    the -D defines and --strip. (The compile's key holds them too, and decides;
    the name keeps one configuration's files from being rebuilt for another's.)
    What it holds is what a package's build/<mode>/ holds today, with the same
    keys, and is kept the same way."""
    settings = json.dumps([DEFINES, STRIP_DEBUG[0], *(["allmethods"] if ALL_METHODS[0] else []),
                           *([f"sanitize={SANITIZE[0]}"] if SANITIZE[0] else [])])
    tag = hashlib.sha256(settings.encode("utf-8")).hexdigest()[:8]
    return folder / SHARED_FOLDER / f"{mode_folder(mode)}-{tag}"


def default_jobs() -> int:
    """Half the logical processors, at least 1: what 'congo test' over a folder
    of packages runs at once unless --jobs says otherwise."""
    return max(1, (os.cpu_count() or 2) // 2)


class ThreadOutput:
    """Stands in for sys.stdout or sys.stderr while packages run on threads:
    what a thread writes goes to the buffer it has set (thread-local), or, for a
    thread with none, to the real stream. A package's output is then printed as
    one block when it ends."""

    def __init__(self, real, local: threading.local, attribute: str):
        self.real = real
        self.local = local
        self.attribute = attribute

    def write(self, text: str) -> int:
        buffer = getattr(self.local, self.attribute, None)
        if buffer is None:
            return self.real.write(text)
        buffer.append(text)
        return len(text)

    def flush(self) -> None:
        if getattr(self.local, self.attribute, None) is None:
            self.real.flush()

    def __getattr__(self, name: str):
        return getattr(self.real, name)


def prewarm_imports(pkg: Package, session: Session, name_filter: str | None) -> None:
    """Compile, now and in order, every library a test or example of the package
    imports that the package build did not compile (stdio, say), so that the
    programs built beside each other later find them current and write nothing
    in the shared folder. What a program's own build compiles, no more. An error
    is left for the program's build to report, in its own block."""
    for folder in (TESTS, EXAMPLES):
        if folder == TESTS and not (pkg.root / TESTS).is_dir():
            continue
        for file in programs(pkg.root / folder, name_filter):
            try:
                lone = lone_package(file)
                restore(lone, session.registry)
                order = build_order(lone, session.registry)
                if len(order) > 1:
                    session.compile(order[:-1], lone, announce=False)
            except CongoError:
                pass


def run_packages_in_parallel(manifests: list[Path], jobs: int, mode: str,
                             args: argparse.Namespace, shared: Path | None,
                             later: list, total: Tally) -> None:
    """'congo test' over a folder, several packages at once. First, one at a
    time, every package is built (the shared folder is written by one process at
    a time; the tests of a package are built later, beside the run). Then the
    packages' tests and examples run on `jobs` threads, each package's output
    printed as one block when it ends. Quiet tests are left in `later`."""
    prepared: list[tuple[Package, Session, Tally]] = []
    for manifest in manifests:
        pkg = read_manifest(manifest)
        if skip_for_host(pkg):
            continue
        tally = Tally()
        session = prepare_package(pkg, mode, shared, tally)
        if session is None:
            total.add(tally)
        else:
            if pkg.output == "library":
                prewarm_imports(pkg, session, args.name)
            prepared.append((pkg, session, tally))
    say("Running", f"{len(prepared)} packages, {jobs} at a time")
    local = threading.local()
    real_out, real_err = sys.stdout, sys.stderr
    print_lock = threading.Lock()

    def work(item: tuple[Package, Session, Tally]) -> Tally:
        pkg, session, tally = item
        local.out, local.err = [], []
        try:
            say("Running", f"{pkg.label()} ({pkg.root})")
            run_package(pkg, session, mode, args.name, args.bless, later, tally)
        except Exception as exc:    # a crash of Congo's own, counted as a failure
            print(f"error: {pkg.name}: {type(exc).__name__}: {exc}", file=sys.stderr)
            tally.failed += 1
            tally.failures.append(f"{pkg.name}: congo crashed: {exc}")
        finally:
            out, err = "".join(local.out), "".join(local.err)
            local.out = local.err = None
            with print_lock:
                real_out.write(out)
                real_out.flush()
                real_err.write(err)
                real_err.flush()
        return tally

    sys.stdout = ThreadOutput(real_out, local, "out")
    sys.stderr = ThreadOutput(real_err, local, "err")
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
            for tally in pool.map(work, prepared):
                total.add(tally)
    finally:
        sys.stdout, sys.stderr = real_out, real_err


def cmd_test(args: argparse.Namespace) -> int:
    mode = "release" if args.release else "debug"
    here = Path.cwd()
    # A folder of packages (a registry folder such as packages/) that is not a
    # package itself: each package in it is tested
    manifests = [] if (here / MANIFEST).is_file() else package_manifests(here)
    if args.only is not None:
        if not manifests:
            raise CongoError("--only names packages of a folder of packages, and this is not one")
        wanted = [n for n in args.only.split(",") if n]
        known = {m.parent.name for m in manifests}
        unknown = [n for n in wanted if n not in known]
        if unknown:
            raise CongoError("--only names no such package: " + ", ".join(unknown))
        manifests = [m for m in manifests if m.parent.name in set(wanted)]
    if not manifests:
        manifests = [current_package_manifest()]
    total = Tally()
    later: list = []
    shared = shared_folder(here, mode) if len(manifests) > 1 else None
    jobs = args.jobs if args.jobs is not None else default_jobs()
    if jobs < 1:
        raise CongoError("--jobs must be 1 or more")
    if jobs == 1 or len(manifests) < 2:
        for manifest in manifests:
            total.add(test_package(read_manifest(manifest), mode, args.name, args.bless,
                                   later if len(manifests) > 1 else None, shared))
    else:
        run_packages_in_parallel(manifests, jobs, mode, args, shared, later, total)
    if later:
        say("Quiet", f"{len(later)} test(s), one at a time, nothing else running")
        for pkg, session, file, _ in later:
            print(f"     {pkg.name}:", flush=True)
            run_one_test(pkg, session, file, mode, args.bless, total)
    if args.name is not None and not (total.passed + total.failed + total.skipped + len(total.unrun)
                                      + total.tests_built + total.built + total.unbuilt + len(total.absent)
                                      + total.broken):
        raise CongoError(f"no test or example has '{args.name}' in its name")
    if len(manifests) > 1:
        say("Result", f"{len(manifests)} packages: {total.summary()}")
    if not total.ok():
        print("failed:\n" + indent("\n".join(total.failures), "    "), file=sys.stderr)
        return 1
    return 0


BENCH = "bench"
BENCH_TIMEOUT = 600   # seconds a bench program may run unless bench/<name>.timeout says otherwise
BENCH_ENV = "CONE_BENCH_LINES"
BENCH_PREFIX = "@bench\t"


def read_bench_file(path: Path) -> dict[str, tuple[float, float, int]]:
    """A results file: name, medianNs, madNs, rounds on each tab-separated line."""
    if not path.is_file():
        raise CongoError(f"no results file {path}")
    found: dict[str, tuple[float, float, int]] = {}
    for n, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip():
            continue
        parts = line.split("\t")
        try:
            if len(parts) < 4:
                raise ValueError
            found[parts[0]] = (float(parts[1]), float(parts[2]), int(parts[3]))
        except ValueError:
            raise CongoError(f"{path}:{n}: not a results line (name, medianNs, madNs, rounds,"
                             f" tab-separated)") from None
    return found


def bench_compare(old: dict[str, tuple[float, float, int]],
                  new: dict[str, tuple[float, float, int]]) -> list[str]:
    """One line for each bench: name, old and new median ns, and new / old."""
    lines = []
    width = max([len(n) for n in [*old, *new]] + [4])
    lines.append(f"{'name'.ljust(width)}  {'old ns':>12}  {'new ns':>12}  {'new/old':>8}")
    for name in sorted({*old, *new}):
        if name not in old:
            lines.append(f"{name.ljust(width)}  {'-':>12}  {new[name][0]:>12.3f}  {'new':>8}")
        elif name not in new:
            lines.append(f"{name.ljust(width)}  {old[name][0]:>12.3f}  {'-':>12}  {'gone':>8}")
        else:
            o, n = old[name][0], new[name][0]
            ratio = f"{n / o:.2f}" if o > 0 else "-"
            lines.append(f"{name.ljust(width)}  {o:>12.3f}  {n:>12.3f}  {ratio:>8}")
    return lines


def cmd_bench(args: argparse.Namespace) -> int:
    """'congo bench': build each program of the package's bench folder in release,
    run it alone, show its benches and save them in bench/results/<tag>.txt."""
    pkg = current_package()
    folder = pkg.root / BENCH
    if not folder.is_dir():
        raise CongoError(f"{pkg.name} has no {BENCH} folder: put .cone programs that call"
                         f" testing.bench in {shown(folder)}")
    old = read_bench_file(Path(args.compare)) if args.compare else None
    files = programs(folder, args.name)
    if not files:
        raise CongoError(f"{shown(folder)} holds no .cone program"
                         + (f" with '{args.name}' in its name" if args.name else ""))
    if pkg.output != "library":
        raise CongoError(f"{pkg.name} is an executable package, and a bench imports the"
                         f" package it times; only a library can be imported")
    tag = args.tag or time.strftime("%Y%m%d-%H%M%S")
    if not re.fullmatch(r"[A-Za-z0-9._-]+", tag):
        raise CongoError(f"--tag '{tag}': use letters, digits, '.', '_' and '-' only")
    tally = Tally()
    session = prepare_package(pkg, "release", None, tally)
    if session is None:
        return 1
    results: dict[str, tuple[float, float, int]] = {}
    failed: list[str] = []
    os.environ[BENCH_ENV] = "1"
    try:
        for file in files:
            say("Benching", file.stem)
            into = session.out / BENCH / file.stem
            try:
                exe = build_program(session, file, into, pkg)
            except CongoError as exc:
                print(f"error: {exc}", file=sys.stderr)
                failed.append(f"{file.stem}: does not build")
                continue
            limit = test_timeout(file, BENCH_TIMEOUT, "bench")
            ran = run_program(exe, into, limit, f"{pkg.name}-{file.stem}", pkg.root, 0)
            out = ran.stdout.decode("utf-8", errors="replace")
            for line in out.splitlines():
                if not line.startswith(BENCH_PREFIX):
                    print(line, flush=True)
                    continue
                parts = line[len(BENCH_PREFIX):].split("\t")
                try:
                    name = " ".join(parts[:-3])
                    med, mad, rounds = float(parts[-3]), float(parts[-2]), int(parts[-1])
                except (ValueError, IndexError):
                    print(line, flush=True)
                    continue
                results[name] = (med, mad, rounds)
                print(f"     {name}: {med:.3f} ns/call (median of {rounds}, MAD {mad:.3f})",
                      flush=True)
            if ran.returncode is None:
                failed.append(f"{file.stem}: timed out after {limit} seconds")
            elif ran.returncode != 0:
                err = ran.stderr.decode("utf-8", errors="replace")
                print(indent(last_lines(err)), file=sys.stderr, flush=True)
                failed.append(f"{file.stem}: exit status {ran.returncode}")
    finally:
        del os.environ[BENCH_ENV]
    out_file = folder / "results" / f"{tag}.txt"
    out_file.parent.mkdir(parents=True, exist_ok=True)
    body = "".join(f"{name}\t{m:.3f}\t{d:.3f}\t{r}\n" for name, (m, d, r) in results.items())
    out_file.write_text(body, encoding="utf-8", newline="\n")
    say("Wrote", f"{len(results)} bench(es) to {shown(out_file)}")
    if old is not None:
        print("\n".join(bench_compare(old, results)))
    if failed:
        print("failed:\n" + indent("\n".join(failed), "    "), file=sys.stderr)
        return 1
    return 0


def add_define_argument(parser: argparse.ArgumentParser) -> None:
    """TEMPORARY, a provisional mechanism whose final design is open: '-D',
    handed to conec as it is given, which checks it."""
    parser.add_argument("-D", "--define", action="append", default=[], metavar="NAME[=INT]",
                        help="define NAME (1) or NAME=INT for #defined and #define in every"
                             " compile of the build (provisional)")


def add_strip_argument(parser: argparse.ArgumentParser) -> None:
    """'--strip': no debug info in any compile of the build, and no PDB."""
    parser.add_argument("--strip", action="store_true",
                        help="emit no debug info (and, on Windows, no PDB); a native"
                             " build otherwise carries function names and line tables")


def add_all_warnings_argument(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--all-warnings", action="store_true",
                        help="show the warnings of library packages too; by default only"
                             " the project's own are shown")


def add_allmethods_argument(parser: argparse.ArgumentParser) -> None:
    """'--allmethods': conec makes and checks every method of every instance."""
    parser.add_argument("--allmethods", action="store_true",
                        help="make and check every method of every generic type's instance,"
                             " referred to or not")


def add_lto_argument(parser: argparse.ArgumentParser) -> None:
    """'--lto' and '--no-lto': whether a release build is optimised across its
    packages by ThinLTO (lto_wanted)."""
    parser.add_argument("--lto", action="store_true",
                        help="with --release, optimise across the packages at link time"
                             " (ThinLTO), as build and run do without being told")
    parser.add_argument("--no-lto", action="store_true",
                        help="do not optimise across the packages; a release build then goes"
                             " in build/release-nolto")


def lto_wanted(command: str, release: bool, lto: bool, no_lto: bool,
               sanitize: str | None) -> bool:
    """Whether a build optimises across its packages at link time (ThinLTO):
    'build' and 'run' of a release build do, unless told --no-lto or built
    under a sanitizer; the other commands only when told --lto. --lto without
    --release, or with --no-lto, is refused before this is asked."""
    return release and not no_lto and (lto or (command in ("build", "run") and not sanitize))


def add_cache_argument(parser: argparse.ArgumentParser) -> None:
    """'--no-cache': compile every package of the build, as if no compile
    before had left anything (README.md, "What a build does"), and capture
    Visual Studio's environment afresh (MsvcEnvironment)."""
    parser.add_argument("--no-cache", action="store_true",
                        help="compile everything, whatever an earlier build left, and"
                             " capture Visual Studio's environment again")
    parser.add_argument("--no-cnmalloc", action="store_true",
                        help="Windows: link the C runtime's heap, not cnmalloc (the default;"
                             " [build] cnmalloc = false in congo.toml does it for a package)")


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(prog="congo", description="The Cone build tool.")
    sub = parser.add_subparsers(dest="command", required=True, metavar="command")
    new = sub.add_parser("new", help="make a package folder")
    new.add_argument("name", help="the package's name")
    new.add_argument("path", nargs="?", help="the folder to make (default: the name)")
    new.add_argument("--lib", action="store_true",
                     help="a library package, whose include file its build generates")
    new.set_defaults(func=cmd_new)
    init = sub.add_parser("init", help="make a package of the current folder")
    init.add_argument("name", nargs="?", help="the package's name (default: the folder's)")
    init.add_argument("--lib", action="store_true",
                      help="a library package, whose include file its build generates")
    init.set_defaults(func=cmd_init)
    for name, func, text in (("build", cmd_build, "build this package"),
                             ("layout", cmd_layout, "build this package and print its types' sizes,"
                                                    " field offsets and padding"),
                             ("run", cmd_run, "build this package or a lone file, and run it")):
        p = sub.add_parser(name, help=text)
        p.add_argument("--release", action="store_true", help="an optimised build")
        add_define_argument(p)
        add_strip_argument(p)
        add_lto_argument(p)
        add_allmethods_argument(p)
        add_all_warnings_argument(p)
        add_sanitize_argument(p)
        add_cache_argument(p)
        if name == "run":
            p.add_argument("file", nargs="?", help="a lone .cone file, run with no manifest")
            p.add_argument("--example", nargs="?", const="", default=None, metavar="NAME",
                           help="run examples/NAME.cone of this package; with no name,"
                                " list the examples")
            p.epilog = "Arguments after '--' are passed to the program."
        p.set_defaults(func=func)
    check = sub.add_parser("check", help="report this package's errors, as a build would, and"
                                         " write nothing for it (what it imports is built)")
    check.add_argument("--release", action="store_true", help="check as a release build")
    add_define_argument(check)
    add_cache_argument(check)
    check.set_defaults(func=cmd_check)
    native = sub.add_parser("native", help="list the native libraries this package and what it"
                                           " imports need, with their versions, where each comes"
                                           " from, and their licences (fetching any to download)")
    native.add_argument("file", nargs="?", help="a lone .cone file, as 'congo run' takes")
    native.set_defaults(func=cmd_native)
    doc = sub.add_parser("doc", help="write this package's documentation: build/doc/<name>.json from"
                                     " conec --docs, and <name>.html (what its '///' and '//!' say)")
    doc.add_argument("--open", action="store_true", help="open the page when it is written")
    doc.add_argument("--all", action="store_true", help="document every package under packages/")
    add_define_argument(doc)
    add_cache_argument(doc)
    doc.set_defaults(func=cmd_doc)
    test = sub.add_parser("test", help="build this package, run its tests and build its"
                                       " examples")
    test.add_argument("name", nargs="?",
                      help="only the tests and examples whose file name contains this")
    test.add_argument("--release", action="store_true", help="an optimised build")
    add_define_argument(test)
    add_strip_argument(test)
    add_lto_argument(test)
    add_allmethods_argument(test)
    add_all_warnings_argument(test)
    add_sanitize_argument(test)
    add_cache_argument(test)
    test.add_argument("-j", "--jobs", type=int, default=None, metavar="N",
                      help="over a folder of packages, run N packages' tests at once"
                           " (default: half the logical processors); 1 runs the packages"
                           " one at a time, build and run together, as before")
    test.add_argument("--only", metavar="A,B,C", default=None,
                      help="over a folder of packages, test only these packages (by folder"
                           " name, comma-separated), run as the whole folder is run;"
                           " an unknown name is an error")
    test.add_argument("--no-run", action="store_true",
                      help="build the tests and examples as a test does, and run none:"
                           " the result counts what built and what failed to build")
    test.add_argument("--clean-passed", action="store_true",
                      help="delete each test's and example's build folder once it has"
                           " passed (or, with --no-run, built); a failure's is kept")
    test.add_argument("--bless", action="store_true",
                      help="write the expected output of a test that has none, from a"
                           " run; check it by hand against the source")
    test.set_defaults(func=cmd_test)
    bench = sub.add_parser("bench", help="build and run this package's bench programs in"
                                         " release, and save their timings")
    bench.add_argument("name", nargs="?",
                       help="only the programs whose file name contains this")
    bench.add_argument("--tag", default=None,
                       help="the results file is bench/results/<tag>.txt (default: the date and time)")
    bench.add_argument("--compare", metavar="FILE", default=None,
                       help="a results file of an earlier run: print old, new and new/old")
    bench.set_defaults(func=cmd_bench, release=True)
    clean = sub.add_parser("clean", help="delete what a build wrote")
    clean.add_argument("file", nargs="?", help="a lone .cone file whose build to delete")
    clean.set_defaults(func=cmd_clean)
    publish = sub.add_parser("publish", help="point an index registry at this package's"
                                             " current commit")
    publish.add_argument("--registry", metavar="URL",
                         help="the index to publish to (default: the first [registry] indexes)")
    publish.set_defaults(func=cmd_publish)
    update = sub.add_parser("update", help="bring this installed Cone to the newest release")
    how = update.add_mutually_exclusive_group()
    how.add_argument("--check", action="store_true",
                     help="say what is installed and what is newest, and change nothing")
    how.add_argument("--rollback", action="store_true",
                     help="go back to the release the last update replaced")
    update.set_defaults(func=cmd_update)
    # What follows '--' is the program's, and argparse never sees it
    program_args: list[str] = []
    if "--" in argv:
        at = argv.index("--")
        argv, program_args = argv[:at], argv[at + 1:]
    args = parser.parse_args(argv)
    args.args = program_args
    return args


def utf8_streams() -> None:
    """Congo writes UTF-8, as Cone programs and their expected output are.
    Python's own choice for a stream that is not a console is the locale's code
    page (1252 on most Windows machines), which cannot hold most of Unicode: a
    test's failure diff with a character outside it raised UnicodeEncodeError
    when stdout was a pipe. A console is unaffected, as Python already writes
    it UTF-8; 'replace' covers what UTF-8 cannot encode, a lone surrogate."""
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")


def add_sanitize_argument(parser: argparse.ArgumentParser) -> None:
    """'--sanitize=<kind>': a sanitizer build (Linux only for now)."""
    parser.add_argument("--sanitize", choices=SANITIZE_KINDS, default=None, metavar="KIND",
                        help="build under a sanitizer: address, thread or leak (Linux only for now);"
                             " loads and stores in Cone code are checked, except under leak,"
                             " which only looks for lost blocks at exit; the link takes -fsanitize=KIND")


def sanitize_refusal(kind: str | None, host: str) -> str | None:
    """The message refusing --sanitize where it cannot link, or None."""
    if kind and host != "linux":
        return "--sanitize is Linux only for now"
    return None


def main(argv: list[str] | None = None) -> int:
    if sys.version_info < (3, 11):
        print("congo: needs Python 3.11 or later", file=sys.stderr)
        return 1
    utf8_streams()
    hard_errors_to_status()
    args = parse_args(sys.argv[1:] if argv is None else argv)
    DEFINES[:] = getattr(args, "define", [])
    USE_CACHE[0] = not getattr(args, "no_cache", False)
    CNMALLOC[0] = not getattr(args, "no_cnmalloc", False)
    STRIP_DEBUG[0] = getattr(args, "strip", False)
    ALL_METHODS[0] = getattr(args, "allmethods", False)
    ALL_WARNINGS[0] = getattr(args, "all_warnings", False)
    NO_RUN[0] = getattr(args, "no_run", False)
    CLEAN_PASSED[0] = getattr(args, "clean_passed", False)
    SANITIZE[0] = getattr(args, "sanitize", None)
    refusal = sanitize_refusal(SANITIZE[0], HOST_OS)
    if refusal:
        print(f"congo: error: {refusal}", file=sys.stderr)
        return 1
    lto, no_lto = getattr(args, "lto", False), getattr(args, "no_lto", False)
    if lto and no_lto:
        print("congo: error: --lto and --no-lto contradict each other", file=sys.stderr)
        return 1
    if lto and not args.release:
        print("congo: error: --lto optimises a release build: add --release", file=sys.stderr)
        return 1
    LTO[0] = lto_wanted(args.command, getattr(args, "release", False), lto, no_lto, SANITIZE[0])
    try:
        return args.func(args)
    except CongoError as exc:
        print(f"congo: error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
