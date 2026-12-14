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
    done = subprocess.run([str(conec), "--check", "-o", str(out), str(src)], cwd=REPO,
                          capture_output=True, text=True, timeout=300)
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


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser()
    p.add_argument("--conec", type=Path, default=REPO / "build" / "x64-release" / ("conec.exe" if sys.platform == "win32" else "conec"))
    p.add_argument("codes", nargs="*")
    a = p.parse_args(argv)
    return check_all(a.conec, a.codes)


if __name__ == "__main__":
    sys.exit(main())
