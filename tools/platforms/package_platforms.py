#!/usr/bin/env python3
"""Package platforms: what each package's [package] os and reaches declare, and the checks that
hold the packages to them (lane 773, row 565, the survey is
Ruminations/package-platform-map-2026-11-19.md; reaches is row 1072).

Usage (run it from anywhere):
  package_platforms.py list [--os linux] [--lacks FILE]   one line per package: <name> <status> <why>
        status is run (the package claims the system and the box can build its library),
        skipped (it declares other systems only; why is its reason), or
        unverifiable (it claims the system but its library needs a library the box lacks, per
        --lacks). A run package whose tests or examples need such a library says which:
        "<name> run skips tests/window (sdl), examples/clear (sdl)".
  package_platforms.py run  [--os linux] [--lacks FILE]   only the names with status run, one line
  package_platforms.py static                             the static checks; prints each offence,
        exit 1 if there is one:
        - a package that claims Linux has a src file with @c(system) externs and no '#os' guard
          anywhere in it, or imports a package that does not claim Linux;
        - a package's library reaches a heavy package its [package] reaches does not list, or
          lists one it does not reach.
  package_platforms.py table                              <name> <systems> lines, for the catalogue

Options, any number of each:
  --packages DIR   a folder of packages; default ../../packages beside this file
  --report DIR     another folder of packages, whose packages 'static' reports ("report only: ...")
                   and never fails on: a repository that has not yet declared its reaches
Folders resolve imports between each other, so --report alone adds to the default folder.

A heavy package is one whose [link] or [link.<system>] names a library not every system has
(Congo's OS_LIBRARIES), and vulkan and openxr, which link nothing and open a loader. A package's
library is what the imports of its src/ and gpu/ reach, read by Congo's own scanner; its tests and
examples are not part of it, and a package does not list itself.

The reason of a skipped package is the comment lines directly above its `os` line in congo.toml,
or "declared <systems> only" where there are none.

The --lacks file lists, one per line, the C libraries the box cannot link (for the Linux test box:
SDL3); '#' starts a comment. A test or example needs one where a package it imports, or one those
reach through src/ and gpu/, links it; congo test skips such a program and runs the rest.
"""
import re
import sys
import tomllib
from collections import deque
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "congo"))
import congo  # noqa: E402  (Congo's manifest reader and header scanner)

SYSTEM_RE = re.compile(r"@c\(system\)")
GUARD_RE = re.compile(r"#os\b")
# Packages that link nothing and open a library at run time
LOADERS = frozenset(("vulkan", "openxr"))
PROGRAM_FOLDERS = ("tests", "examples")


class Package:
    def __init__(self, folder: Path, report_only: bool):
        self.folder = folder
        self.report_only = report_only
        self.manifest = congo.read_manifest(folder / congo.MANIFEST)
        self.name = self.manifest.name
        self.os = self.manifest.os
        self.reaches = self.manifest.reaches
        text = (folder / congo.MANIFEST).read_text(encoding="utf-8")
        link = tomllib.loads(text).get("link", {})
        # (system, library): system None for the plain [link]
        self.libs = [(None, lib) for lib in link.get("libraries", [])]
        for system in congo.LINK_SYSTEMS:
            self.libs += [(system, lib) for lib in link.get(system, {}).get("libraries", [])]
        # the libraries of the [native.<name>] tables, plain and for each system
        for native in tomllib.loads(text).get("native", {}).values():
            self.libs += [(None, lib) for lib in native.get("libraries", [])]
            for system in congo.LINK_SYSTEMS:
                self.libs += [(system, lib) for lib in native.get(system, {}).get("libraries", [])]
        self.heavy = (self.name in LOADERS
                      or any(lib.lower() not in congo.OS_LIBRARIES for _, lib in self.libs))
        self.reason = self._reason(text)
        self.unit = None          # congo's scanned and resolved package
        self.imports: list[str] = []   # the packages src/ and gpu/ import
        self.fault = ""           # why Congo could not scan or resolve it

    def _reason(self, text: str) -> str:
        lines = text.splitlines()
        for i, line in enumerate(lines):
            if re.match(r"\s*os\s*=", line):
                above = []
                j = i - 1
                while j >= 0 and lines[j].lstrip().startswith("#"):
                    above.insert(0, lines[j].lstrip().lstrip("#").strip())
                    j -= 1
                if above:
                    return " ".join(above)
        return "declared " + " and ".join(self.os) + " only"

    def source_files(self):
        for f in sorted((self.folder / "src").rglob("*.cone")):
            yield f

    def where(self, dep: str) -> str:
        """The file and line of the package's first import of dep."""
        imp = congo.first_import(self.unit, dep)
        try:
            file = imp.file.resolve().relative_to(self.manifest.root).as_posix()
        except ValueError:
            file = imp.file.name
        return f"{file.removeprefix('src/')}:{imp.line}"


def load(folders: list[tuple[Path, bool]]) -> dict[str, Package]:
    found: dict[str, Package] = {}
    for folder, report_only in folders:
        for manifest in sorted(folder.glob("*/" + congo.MANIFEST)):
            pkg = Package(manifest.parent, report_only)
            found.setdefault(pkg.name, pkg)
    registry = congo.Registry([])
    registry.packages = {name: pkg.manifest for name, pkg in found.items()}
    for pkg in found.values():
        try:
            pkg.unit = congo.resolve_imports(pkg.manifest, congo.scan_package(pkg.manifest),
                                             registry)
        except congo.CongoError as exc:
            pkg.fault = str(exc)
            continue
        pkg.imports = [dep for dep in pkg.unit.deps if dep != pkg.name]
    return found


def reached(found: dict[str, Package], start: list[str]) -> dict[str, str | None]:
    """Every package the start packages reach through src/ and gpu/ imports, with the package
    each was first reached from (None for a start): breadth first, so a chain is a shortest one."""
    came: dict[str, str | None] = {name: None for name in start}
    todo = deque(start)
    while todo:
        here = todo.popleft()
        for dep in found[here].imports:
            if dep not in came:
                came[dep] = here
                todo.append(dep)
    return came


def chain(found: dict[str, Package], came: dict[str, str | None], leaf: str) -> str:
    names = [leaf]
    while came[names[0]] is not None:
        names.insert(0, came[names[0]])
    text = names[0]
    for frm, to in zip(names, names[1:]):
        text += f" -> {to} ({found[frm].where(to)})"
    return text


def reaches_check(found: dict[str, Package], pkg: Package) -> list[str]:
    came = reached(found, [pkg.name])
    heavy = [n for n in came if n != pkg.name and found[n].heavy]
    bad = [f"{pkg.name}: reaches {leaf}, which its [package] reaches does not list:"
           f" {chain(found, came, leaf)}" for leaf in sorted(heavy) if leaf not in pkg.reaches]
    for listed in pkg.reaches:
        if listed in heavy:
            continue
        if listed in came and listed != pkg.name:
            why = "which is not a heavy package"
        else:
            why = "which its library does not reach"
        bad.append(f"{pkg.name}: [package] reaches lists {listed}, {why}: take it out")
    return bad


def lacking(found: dict[str, Package], names, system: str, lacks: set[str]) -> list[tuple[str, str]]:
    """The (package, library) pairs among names whose library the box lacks."""
    return sorted({(n, lib) for n in names for only, lib in found[n].libs
                   if only in (None, system) and lib.lower() in lacks})


def skipped_programs(found: dict[str, Package], pkg: Package, system: str,
                     lacks: set[str]) -> list[str]:
    out = []
    for folder in PROGRAM_FOLDERS:
        for file in sorted((pkg.folder / folder).glob("*.cone")):
            imports = [i.name for i in congo.scan_header(file).imports if i.name in found]
            missing = lacking(found, reached(found, imports), system, lacks)
            if missing:
                leaves = ", ".join(dict.fromkeys(n for n, _ in missing))
                out.append(f"{folder}/{file.stem} ({leaves})")
    return out


def statuses(found: dict[str, Package], system: str, lacks: set[str]):
    for name, pkg in found.items():
        if system not in pkg.os:
            yield name, "skipped", pkg.reason
            continue
        missing = lacking(found, reached(found, [name]), system, lacks)
        if missing:
            libs = ", ".join(sorted({lib for _, lib in missing}))
            yield name, "unverifiable", f"needs {libs}, which the box lacks"
            continue
        skips = skipped_programs(found, pkg, system, lacks) if lacks else []
        yield name, "run", "skips " + ", ".join(skips) if skips else ""


def static_check(found: dict[str, Package]) -> list[tuple[Package, str]]:
    """Offences, each with its package."""
    bad = []
    for name, pkg in found.items():
        if pkg.fault:
            bad.append((pkg, f"{name}: Congo cannot read its imports: {pkg.fault}"))
        if "linux" in pkg.os:
            for f in pkg.source_files():
                text = f.read_text(encoding="utf-8", errors="replace")
                if SYSTEM_RE.search(text) and not GUARD_RE.search(text):
                    bad.append((pkg, f"{name}: claims linux, but"
                                f" {f.relative_to(pkg.folder).as_posix()} has @c(system) externs"
                                " and no #os guard"))
            for dep in sorted(pkg.imports):
                if "linux" not in found[dep].os:
                    bad.append((pkg, f"{name}: claims linux, but imports {dep}, which does not"))
        bad += [(pkg, line) for line in reaches_check(found, pkg)]
    return bad


def main(argv: list[str]) -> int:
    args = argv[1:]
    if not args:
        print(__doc__)
        return 2
    cmd = args.pop(0)
    opts = {"--os": "linux", "--lacks": None}
    packages, reports = [], []
    while args:
        key = args.pop(0)
        if key not in (*opts, "--packages", "--report") or not args:
            print(f"unknown or incomplete option {key}", file=sys.stderr)
            return 2
        value = args.pop(0)
        if key == "--packages":
            packages.append(Path(value))
        elif key == "--report":
            reports.append(Path(value))
        else:
            opts[key] = value
    packages = packages or [HERE.parents[1] / "packages"]
    for folder in packages + reports:
        if not folder.is_dir():
            print(f"no folder of packages {folder}", file=sys.stderr)
            return 2
    try:
        found = load([(f, False) for f in packages] + [(f, True) for f in reports])
    except congo.CongoError as exc:
        print(exc)
        return 1
    lacks = set()
    if opts["--lacks"]:
        for line in Path(opts["--lacks"]).read_text(encoding="utf-8").splitlines():
            line = line.split("#")[0].strip().lower()
            if line:
                lacks.add(line)
    if cmd == "list":
        for name, status, why in statuses(found, opts["--os"], lacks):
            print(f"{name} {status}" + (f" {why}" if why else ""))
    elif cmd == "run":
        print(" ".join(n for n, s, _ in statuses(found, opts["--os"], lacks) if s == "run"))
    elif cmd == "table":
        for name, pkg in found.items():
            print(f"{name} {','.join(pkg.os)}")
    elif cmd == "static":
        bad = static_check(found)
        # The report-only offences first, so the failing ones end the output
        for pkg, line in bad:
            if pkg.report_only:
                print(f"report only: {line}")
        failing = [line for pkg, line in bad if not pkg.report_only]
        for line in failing:
            print(line)
        if failing:
            return 1
        print(f"static: ok, {len(found)} packages")
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
