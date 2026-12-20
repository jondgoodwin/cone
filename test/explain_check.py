"""Every compiler/c/doc/diagnostics/explain/NNNN.md carries a wrong example and a
fixed one (the first ```cone block under '## Wrong' and under '## Fixed'). The
wrong one must be refused with exactly Error NNNN; the fixed one must compile.
Run by a whole-suite run of test/run.py; on its own:
    python test/explain_check.py [--conec PATH] [NNNN ...]
Exit 0 when every example behaves."""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from _run import LONG, run as run_limited  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
EXPLAIN = REPO / "compiler" / "c" / "doc" / "diagnostics" / "explain"
BLOCK = re.compile(r"^## (Wrong|Fixed)\s*\n+```cone\n(.*?)\n```", re.M | re.S)
ERR = re.compile(r"^(?:Error|Warning) (\d+):", re.M)


def examples(path: Path) -> dict[str, str]:
    return {m.group(1): m.group(2) + "\n" for m in BLOCK.finditer(path.read_text(encoding="utf8"))}


def compile_check(conec: Path, source: str, work: Path) -> tuple[int, str]:
    src = work / "example.cone"
    src.write_text(source, encoding="utf8")
    out = work / "out"
    out.mkdir(exist_ok=True)
    done = run_limited([str(conec), "--check", "-o", str(out), str(src)], LONG, cwd=REPO,
                       capture_output=True, text=True)
    return done.returncode, done.stdout + done.stderr


def check_all(conec: Path, only: list[str]) -> int:
    failures = 0
    files = sorted(EXPLAIN.glob("*.md"))
    if only:
        files = [f for f in files if f.stem in only]
    for path in files:
        code = path.stem
        ex = examples(path)
        if set(ex) != {"Wrong", "Fixed"}:
            print(f"explain/{path.name}: needs a '## Wrong' and a '## Fixed' cone block")
            failures += 1
            continue
        with tempfile.TemporaryDirectory() as tmp:
            status, text = compile_check(conec, ex["Wrong"], Path(tmp))
            codes = sorted(set(ERR.findall(text)))   # a note on the other site repeats the code
            if codes != [code]:
                print(f"explain/{path.name}: the wrong example gives {codes or 'no error'}, not [{code}]\n{text}")
                failures += 1
            status, text = compile_check(conec, ex["Fixed"], Path(tmp))
            if status != 0 or ERR.search(text):
                print(f"explain/{path.name}: the fixed example does not compile\n{text}")
                failures += 1
    print(f"explain examples: {len(files)} files, {failures} failures")
    return 1 if failures else 0


HINT = "(conec --explain "


def check_driver(conec: Path) -> int:
    """What conec prints for --explain, and the once-per-code hint line after an error."""
    failures = 0
    out = REPO / "build" / "explain-out"
    out.mkdir(parents=True, exist_ok=True)

    def run(args, source=None):
        with tempfile.TemporaryDirectory() as tmp:
            if source is not None:
                (Path(tmp) / "example.cone").write_text(source, encoding="utf8")
                args = args + [str(Path(tmp) / "example.cone")]
            return run_limited([str(conec)] + args, LONG, cwd=REPO, capture_output=True, text=True)

    def expect(ok, what, got):
        nonlocal failures
        if not ok:
            print(f"explain driver: {what}\n{got}")
            failures += 1

    for code in ("1013", "1048"):
        done = run(["--explain", code])
        expect(done.returncode == 0 and done.stdout.startswith(f"# Error {code}"),
               f"--explain {code} should print a text starting '# Error {code}', exit 0", done.stdout[:200] + done.stderr)
    done = run(["--explain", "1252"])
    expect(done.returncode == 0 and "1252" in done.stdout and not done.stdout.startswith("# Error"),
           "--explain 1252 (no text written) should print its one-line message", done.stdout + done.stderr)
    # two errors of one explained code (1013): the hint line comes once
    two = "mod x;\n\nfn a() i32 {\n  3u8\n}\n\nfn b() i32 {\n  4u8\n}\n\nfn main() i32 {\n  3\n}\n"
    done = run(["--check", "-o", str(out)], two)
    n, hints = len(re.findall(r"^Error 1013:", done.stderr, re.M)), done.stderr.count(HINT)
    expect(n >= 2 and hints == 1 and "(conec --explain 1013 for more)" in done.stderr,
           f"two Error 1013 should give the hint exactly once (errors {n}, hints {hints})", done.stderr)
    # a code with no text written: no hint
    done = run(["--check", "-o", str(out)], "mod x;\n\nfn main() i32 {\n  3;\n")
    expect(re.search(r"^Error 1005:", done.stderr, re.M) and "(conec --explain 1005 " not in done.stderr and "(conec --explain 1510 for more)" in done.stderr,
           "Error 1005 (no text written) should print no hint line, its explained neighbour 1510 should", done.stderr)
    print(f"explain driver: {failures} failures")
    return 1 if failures else 0


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser()
    p.add_argument("--conec", type=Path, default=REPO / "build" / "x64-release" / ("conec.exe" if sys.platform == "win32" else "conec"))
    p.add_argument("codes", nargs="*")
    a = p.parse_args(argv)
    return check_all(a.conec, a.codes) | (0 if a.codes else check_driver(a.conec))


if __name__ == "__main__":
    sys.exit(main())
