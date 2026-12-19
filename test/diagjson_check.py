"""Check conec's --diag-format json output (compiler/c/doc/diagnostics/json-format.md).

Run by run.py (every full run, and `python test/diagjson_check.py <conec>` alone). Compiles
test/diagjson/diag_json.cone, which has one error with a note and one warning, and checks
the JSON Lines it writes: each line parses, the records carry the documented fields, the note
belongs to the error, the closing record counts agree, and text mode is not JSON.
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from _run import LONG, run as run_limited  # noqa: E402

HERE = Path(__file__).resolve().parent
SOURCE = HERE / "diagjson" / "diag_json.cone"


def compile_with(conec: Path, fmt: str | None) -> subprocess.CompletedProcess:
    cmd = [str(conec)]
    if fmt:
        cmd += ["--diag-format", fmt]
    with tempfile.TemporaryDirectory() as out:
        cmd += ["-o", out, str(SOURCE)]
        return run_limited(cmd, LONG, capture_output=True, text=True, encoding="utf-8")


def check(conec: Path) -> list[str]:
    """The problems found, empty when the output is as documented."""
    problems: list[str] = []
    done = compile_with(conec, "json")
    lines = [l for l in done.stderr.splitlines() if l.strip()]
    records = []
    for l in lines:
        try:
            records.append(json.loads(l))
        except ValueError:
            problems.append(f"not JSON: {l!r}")
    if problems:
        return problems
    diags = [r for r in records if "severity" in r]
    summary = [r for r in records if "summary" in r]
    if any(r.get("schema") != 1 for r in records):
        problems.append("a record lacks schema 1")
    if len(summary) != 1 or records[-1] is not summary[0]:
        problems.append("the closing summary record is missing or not last")
    errors = [r for r in diags if r["severity"] == "error"]
    warnings = [r for r in diags if r["severity"] == "warning"]
    if len(errors) != 1 or len(warnings) != 1:
        problems.append(f"expected one error and one warning, got {len(errors)} and {len(warnings)}")
        return problems
    if summary and summary[0]["summary"] != {"errors": 1, "warnings": 1}:
        problems.append(f"summary is {summary[0]['summary']}")
    for r in (errors[0], warnings[0]):
        for key in ("code", "message", "file", "line", "col", "endLine", "endCol", "notes"):
            if key not in r:
                problems.append(f"{r['severity']} record lacks {key!r}")
        if not str(r.get("file", "")).endswith("diag_json.cone"):
            problems.append(f"file is {r.get('file')!r}")
    err, warn = errors[0], warnings[0]
    if warn.get("code", 0) < 3000:
        problems.append(f"warning code {warn.get('code')}")
    if err.get("code", 9999) >= 3000:
        problems.append(f"error code {err.get('code')}")
    if err.get("line") != 17 or warn.get("line") != 16:
        problems.append(f"lines: error {err.get('line')}, warning {warn.get('line')}")
    if not err.get("notes") or "variant of Shape" not in err["notes"][0].get("message", ""):
        problems.append(f"the error's note is missing: {err.get('notes')}")
    elif err["notes"][0].get("line") != 11:
        problems.append(f"the note's line is {err['notes'][0].get('line')}")
    if diags and diags[0] is not warn:
        problems.append("records are not in the order the diagnostics occurred")
    if done.returncode == 0:
        problems.append("the compile with an error exited 0")
    text = compile_with(conec, None).stderr
    if "Error " not in text or '{"schema"' in text:
        problems.append("text mode output changed")
    return problems


if __name__ == "__main__":
    found = check(Path(sys.argv[1]))
    for p in found:
        print("diagjson:", p)
    print("diagjson check:", "FAILED" if found else "ok")
    sys.exit(1 if found else 0)
