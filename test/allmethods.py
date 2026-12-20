#!/usr/bin/env python3
"""The differential check for method bodies made on demand.

A generic type instance's method body is cloned, checked and generated only when something refers to it
(compiler/c/doc/nodes/generic.md, "Method bodies on demand"). The independence rule is that what is refused
in a made body, and every answer about a type or callee, is the same whichever other bodies were made. So
each program here is compiled twice, as usual and with --allmethods, which makes every body, and:

  - every diagnostic of the usual compile must appear in the --allmethods one, with the same code, at the same
    place;
  - a program refused as usual must be refused with --allmethods;
  - neither compile may end in a compiler defect or a crash.

What only the --allmethods compile reports is expected: those bodies were not made.

Each compile is 'conec --check', which analyses, generates and verifies, and writes nothing.

    python test/allmethods.py                      the suite's scenarios
    python test/allmethods.py --packages           every package's root, tests and examples
    python test/allmethods.py --tree <dir>         every package's root and tests under <dir> (pegasus3d),
                                                   with <dir> on the package path
    python test/allmethods.py --builds <dir>       every build description a Congo build wrote under <dir>:
                                                   the compile each package really gets (a package of many
                                                   files, or one with sources per system, needs one)
    python test/allmethods.py --suite --packages --tree <dir>
"""

from __future__ import annotations

import argparse
import concurrent.futures
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import run as suite  # noqa: E402  (test/run.py: its scenario loader and diagnostic parser)
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from _run import LONG, run as run_limited  # noqa: E402

REPO = HERE.parent
DEFECT = re.compile(r"Compiler defect|Internal error|Error 1063:")


def suite_programs(groups: list[str]):
    codes = suite.parse_error_codes(REPO / "compiler" / "c" / "shared" / "error.h")
    for scenario in suite.discover(codes, []):
        if scenario.source is None or scenario.category == "driver" or (groups and scenario.group not in groups):
            continue
        seen = set()
        for source in [*scenario.link, scenario.source]:
            if source.suffix not in (".cone", ".conebuild"):
                continue
            for spec in scenario.runs:
                given = spec.options
                if source != scenario.source and scenario.link_options is not None:
                    given = scenario.link_options
                options = tuple(o for o in given if o not in ("--allmethods", "--lto"))
                if (source, options) in seen:
                    continue
                seen.add((source, options))
                yield f"{scenario.name} {source.name} {' '.join(options)}".rstrip(), source, list(options)


def tree_programs(tree: Path, extra: list[str], only: list[str]):
    for folder in sorted(p for p in tree.iterdir() if p.is_dir() and (not only or p.name in only)):
        sources = [folder / "src" / f"{folder.name}.cone"]
        for kind in ("tests", "examples"):
            sources += sorted((folder / kind).glob("*.cone"))
        for source in sources:
            if source.is_file():
                yield source.relative_to(tree).as_posix(), source, list(extra)


def build_programs(folder: Path):
    """Each compile a Congo build under 'folder' made, by the build description it wrote."""
    for source in sorted(folder.rglob("*.conebuild")):
        yield source.relative_to(folder).as_posix(), source, []


def compile_once(conec: Path, source: Path, options: list[str], out: Path, timeout: float):
    command = [str(conec), "--check", *options, "-o", str(out), str(source.relative_to(REPO)
               if source.is_relative_to(REPO) else source)]
    try:
        done = run_limited(command, timeout, cwd=REPO, capture_output=True, text=True, errors="replace")
    except subprocess.TimeoutExpired:
        return None, "", []
    text = done.stderr + done.stdout
    return done.returncode, text, suite.parse_diagnostics(done.stderr)


def key(diagnostic):
    if diagnostic.line is None:
        return (diagnostic.code, None, None, None, diagnostic.message)
    return (diagnostic.code, diagnostic.path, diagnostic.line, diagnostic.col, None)


def compare(conec: Path, label: str, source: Path, options: list[str], scratch: Path, number: int, timeout: float):
    results = []
    for index, extra in enumerate(([], ["--allmethods"])):
        out = scratch / f"{number}-{index}"
        out.mkdir(parents=True, exist_ok=True)
        results.append(compile_once(conec, source, [*options, *extra], out, timeout))
    (code, text, diags), (allcode, alltext, alldiags) = results
    problems = []
    if code is None or allcode is None:
        problems.append(f"timed out ({'usual' if code is None else '--allmethods'} compile)")
        return label, problems, False, False
    for name, status, output in (("usual", code, text), ("--allmethods", allcode, alltext)):
        found = DEFECT.search(output)
        if found:
            line = output[output.rfind("\n", 0, found.start()) + 1:].split("\n", 1)[0]
            problems.append(f"{name} compile: {line}")
        elif status < 0 or status > 100:
            problems.append(f"{name} compile crashed, exit {status}")
    everything = {key(d) for d in alldiags}
    for d in diags:
        if key(d) not in everything:
            where = f"{d.path}:{d.line}:{d.col}" if d.line is not None else "no location"
            problems.append(f"only as usual: {d.code} at {where}: {d.message[:160]}")
    if code != 0 and allcode == 0:
        problems.append(f"refused as usual (exit {code}), accepted with --allmethods")
    more = len(alldiags) > len(diags) or (code == 0 and allcode != 0)
    return label, problems, more, allcode != 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--suite", action="store_true", help="the suite's scenarios (the default)")
    parser.add_argument("--packages", action="store_true", help="every package's root, tests and examples")
    parser.add_argument("--tree", type=Path, action="append", default=[], help="a folder of packages, such as pegasus3d")
    parser.add_argument("--builds", type=Path, action="append", default=[],
                        help="a folder holding Congo builds: every build description under it, compiled both ways")
    parser.add_argument("--only", default="", help="only these suite groups or package folders, comma-separated")
    parser.add_argument("--conec", type=Path, default=None)
    parser.add_argument("-j", "--jobs", type=int, default=4)
    parser.add_argument("--timeout", type=float, default=600)
    parser.add_argument("--list-more", action="store_true", help="name what --allmethods alone refuses")
    args = parser.parse_args()
    conec = (args.conec or suite.default_conec()).resolve()

    only = [name for name in args.only.split(",") if name]
    programs = []
    if args.suite or not (args.packages or args.tree or args.builds):
        programs += list(suite_programs(only))
    for folder in args.builds:
        programs += list(build_programs(folder.resolve()))
    if args.packages:
        programs += list(tree_programs(REPO / "packages", [], only))
    for tree in args.tree:
        programs += list(tree_programs(tree.resolve(), [f"--path={tree.resolve()}"], only))

    violations, extra, refused = [], [], 0
    with tempfile.TemporaryDirectory(prefix="allmethods-") as scratch:
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            jobs = [pool.submit(compare, conec, label, source, options, Path(scratch), number, args.timeout)
                    for number, (label, source, options) in enumerate(programs)]
            # Each violation is printed as its program ends, so a run stopped early says what it saw
            for done, job in enumerate(concurrent.futures.as_completed(jobs), 1):
                label, problems, more, allrefused = job.result()
                if problems:
                    violations.append(label)
                    print(f"VIOLATION {label}")
                    for problem in problems[:12]:
                        print(f"    {problem}")
                if more:
                    extra.append(label)
                refused += allrefused
                if done % 200 == 0:
                    print(f"  {done} of {len(programs)}")
                sys.stdout.flush()

    if args.list_more:
        for label in extra:
            print(f"more with --allmethods: {label}")
    print(f"{len(programs)} programs compiled both ways: {len(violations)} violating the independence rule; "
          f"{refused} refused with --allmethods, {len(extra)} of them reporting more there than as usual")
    return 1 if violations else 0


if __name__ == "__main__":
    sys.exit(main())
