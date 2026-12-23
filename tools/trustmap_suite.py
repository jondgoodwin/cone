#!/usr/bin/env python3
"""Measure the language suite's trust sites: `conec --report-trust` over every case source of test/cases.

trustmap.py covers packages only. This runs each scenario of test/run.py (with its first run's
options) through --report-trust, in one process per case, and counts the unvouched sites by file
and function. A rejecting case may stop at its error: the sites printed up to it still count.

    python tools/trustmap_suite.py [--conec PATH] [--jobs N] [--out DIR] [--groups G ...]

Writes DIR/sites.txt (kind file:line fn) and DIR/by-file.txt (count per file), prints the totals.
"""
import argparse
import collections
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "test"))
import run as suite  # noqa: E402

SITE = re.compile(r"^(deref|ref-from-ptr|intrinsic|extern|reinterpret-text|reinterpret|needstrust|promise|union-read) (.+?):(\d+) (\S+)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--conec", default=str(REPO / "build" / "x64-release" / "conec.exe"))
    ap.add_argument("--jobs", type=int, default=2)
    ap.add_argument("--out", default=str(REPO / "build" / "trustsuite"))
    ap.add_argument("--groups", nargs="*", default=[], help="only these test/cases groups")
    args = ap.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    scenarios = [s for s in suite.discover(suite.parse_error_codes(suite.ERROR_H), []) if s.source
                 and (not args.groups or s.group in args.groups)]

    def one(s):
        opts = list(s.runs[0].options) if s.runs else []
        d = out / "o" / s.group / s.name
        d.mkdir(parents=True, exist_ok=True)
        try:
            r = subprocess.run([args.conec, *opts, "--report-trust", "-o", str(d), s.source_rel],
                               cwd=REPO, capture_output=True, text=True, timeout=120)
            lines = (r.stdout + r.stderr).splitlines()
        except subprocess.TimeoutExpired:
            lines = []
        return s, [m.groups() for m in map(SITE.match, lines) if m]

    sites = set()
    with ThreadPoolExecutor(args.jobs) as ex:
        for s, found in ex.map(one, scenarios):
            for kind, f, line, fn in found:
                sites.add((kind, f.replace("\\", "/"), int(line), fn))
    rows = sorted(sites, key=lambda t: (t[1], t[2], t[0]))
    (out / "sites.txt").write_text("".join(f"{k} {f}:{l} {fn}\n" for k, f, l, fn in rows))
    byfile = collections.Counter(f for _, f, _, _ in rows)
    (out / "by-file.txt").write_text("".join(f"{n} {f}\n" for f, n in sorted(byfile.items())))
    bygroup = collections.Counter(f.split("test/cases/")[-1].split("/")[0] if "test/cases/" in f else "(other)" for _, f, _, _ in rows)
    print(f"scenarios {len(scenarios)}, sites {len(rows)}, files {len(byfile)}")
    for g, n in bygroup.most_common():
        print(f"  {g}: {n}")


main()
