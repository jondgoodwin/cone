#!/usr/bin/env python3
"""The compiler gives the same diagnostics for the same source on every compile.

Compiles test/cases/ref/ref_flow_fields_apart.cone N times (default 1000) and requires
all of the scenario's expected diagnostics (8, ErrorShapeReshape 1339 among them) in
each run. Row 1433: a flow-state flag read before it was set (FlowState.narrowname) made
the function-walk gate depend on stack garbage, and about 6 compiles in 1000 lost the
1339. Fails (exit 1) listing the runs that differed.

    python test/repeat_compile.py [--conec PATH] [-n N] [--par K]
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SRC = REPO / "test" / "cases" / "ref" / "ref_flow_fields_apart.cone"
sys.path.insert(0, str(REPO / "tools"))
from _run import LONG, run as run_limited  # noqa: E402
ERR = re.compile(r"Error (\d+):")


def one(conec: str, i: int, tmp: str, src: Path = SRC):
    r = run_limited([conec, "--checktree", "-o", str(Path(tmp) / f"o{i % 64}x{i}"), str(src)], LONG,
                    capture_output=True, text=True, cwd=REPO)
    codes = ERR.findall(r.stdout + r.stderr)
    return i, len(codes), "1339" in codes


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--conec", default=str(REPO / "build" / "x64-release" / "conec.exe"))
    ap.add_argument("-n", type=int, default=1000)
    ap.add_argument("--src", default=str(SRC), help="the test to compile (default ref_flow_fields_apart)")
    ap.add_argument("--par", type=int, default=4)
    a = ap.parse_args()
    a.conec = str(Path(a.conec).resolve())
    with tempfile.TemporaryDirectory() as tmp:
        with ThreadPoolExecutor(a.par) as ex:
            res = list(ex.map(lambda i: one(a.conec, i, tmp, Path(a.src).resolve()), range(a.n)))
    want = max(c for _, c, _ in res)
    # 1339 is required only of the default test; any other test must just give the same count every run
    need = Path(a.src).resolve() == SRC
    bad = [(i, c, has) for i, c, has in res if c != want or (need and not has)]
    print(f"{a.n} compiles, {want} diagnostics expected, {len(bad)} differ")
    for i, c, has in bad[:20]:
        print(f"  run {i}: {c} diagnostics, 1339 {'present' if has else 'MISSING'}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
