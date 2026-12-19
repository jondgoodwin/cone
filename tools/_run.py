"""Run a command with a time limit, and kill the whole process tree when it expires.

One small helper for the tools and test runners (row 1499): a child that stalls
must not hold a lane for hours. `subprocess.run(timeout=)` kills only the child,
and on Windows a grandchild holding the pipes then keeps `communicate` waiting;
here the tree is killed (taskkill /T on Windows, the process group elsewhere).

    from _run import run, SHORT, LONG
    done = run(["git", "status"], SHORT, capture_output=True, text=True)

A limit that expires raises `RunTimeout` (a `subprocess.TimeoutExpired`) whose
message names the command and the limit. The limits are generous on purpose: a
gate with other lanes building runs several times slower than a machine alone.

`python tools/_run.py` runs the forced-timeout check.
"""
from __future__ import annotations

import os
import subprocess
import sys

SHORT = 180.0    # git, nm, vswhere, a version probe: seconds alone, never minutes
LONG = 1800.0     # a compile, a package test, a tool's whole pass
BUILD = 7200.0    # a compiler or dependency build, or a release step
# Basis (gate logs in C:\src\zz-cone-module-tools, busy machine): the slowest whole suite run was 3394 s,
# the slowest test_congo run 1192 s; no single call here is longer than a whole suite, so BUILD is twice it.
# SHORT: measured alone on 19 Dec: git 0.1-0.4 s, vswhere 0.1 s, vcvars64.bat + set 4.5 s, a powershell probe 2.2 s
# (the slowest short call); the busy-machine slowdown seen is 16x (27 s to 444 s), so 2.2 s -> 35 s, 4.5 s -> 72 s,
# and 180 s is over 2x the slowest (72 s).

IS_WINDOWS = os.name == "nt"


def describe(cmd) -> str:
    text = cmd if isinstance(cmd, str) else subprocess.list2cmdline([str(c) for c in cmd])
    return text if len(text) <= 200 else text[:197] + "..."


class RunTimeout(subprocess.TimeoutExpired):
    def __str__(self) -> str:
        return f"{describe(self.cmd)} did not finish in {self.timeout:g} s and was killed (with its children)"


def kill_tree(process: subprocess.Popen) -> None:
    """Kill `process` and everything it started."""
    if IS_WINDOWS:
        try:
            subprocess.run(["taskkill", "/F", "/T", "/PID", str(process.pid)], capture_output=True, timeout=30)
        except (OSError, subprocess.TimeoutExpired):
            pass
    else:
        import signal
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass
    try:
        process.kill()
    except OSError:
        pass


def run(cmd, timeout: float, *, check: bool = False, capture_output: bool = False, input=None,
        **kwargs) -> subprocess.CompletedProcess:
    """subprocess.run with a required limit; the tree dies when it expires."""
    if timeout is None or timeout <= 0:
        raise ValueError("run: a time limit is required")
    if capture_output:
        kwargs["stdout"] = kwargs["stderr"] = subprocess.PIPE
    if input is not None:
        kwargs["stdin"] = subprocess.PIPE
    if not IS_WINDOWS:
        kwargs.setdefault("start_new_session", True)
    with subprocess.Popen(cmd, **kwargs) as process:
        try:
            out, err = process.communicate(input, timeout=timeout)
        except subprocess.TimeoutExpired:
            kill_tree(process)
            try:
                process.communicate(timeout=30)
            except subprocess.TimeoutExpired:
                pass
            raise RunTimeout(cmd, timeout) from None
        except BaseException:
            kill_tree(process)
            raise
        code = process.poll()
    if check and code:
        raise subprocess.CalledProcessError(code, cmd, out, err)
    return subprocess.CompletedProcess(process.args, code, out, err)


CONNECT = 30.0    # a connection that is not made in this is not going to be
TOTAL = 1800.0    # a whole download, the slowest being a release's Python zip (about 10 MB)


def fetch(url: str, out, total: float = TOTAL, connect: float = CONNECT) -> int:
    """Write the body of `url` to the binary file `out`; returns its size.

    `connect` bounds the connection and each wait for the next bytes (urllib's socket timeout); `total`
    bounds the whole download. Expiry raises TimeoutError (an OSError) naming the url and the limit."""
    import time
    import urllib.request
    deadline = time.monotonic() + total
    size = 0
    with urllib.request.urlopen(url, timeout=connect) as response:
        while True:
            if time.monotonic() > deadline:
                raise TimeoutError(f"{url} was not downloaded in {total:g} s (connect limit {connect:g} s)")
            chunk = response.read1(1 << 16)
            if not chunk:
                return size
            out.write(chunk)
            size += len(chunk)


def selftest() -> int:
    """A child sleeping past a 2 s limit is killed with its own child, and the message names both."""
    import tempfile
    import time
    with tempfile.TemporaryDirectory() as tmp:
        mark = os.path.join(tmp, "grandchild-alive")
        grand = f"import time; time.sleep(6); open({mark!r}, 'w').close()"
        child = "import subprocess, sys, time; subprocess.Popen([sys.executable, '-c', sys.argv[1]]); time.sleep(60)"
        started = time.monotonic()
        try:
            run([sys.executable, "-c", child, grand], 2, capture_output=True, text=True)
        except RunTimeout as expired:
            message = str(expired)
        else:
            print("FAIL: no timeout raised")
            return 1
        took = time.monotonic() - started
        time.sleep(6)  # the grandchild would have written its file by now
        problems = []
        if took > 15:
            problems.append(f"took {took:.1f} s for a 2 s limit")
        if "did not finish in 2 s" not in message or "-c" not in message:
            problems.append(f"message does not name command and limit: {message!r}")
        if os.path.exists(mark):
            problems.append("the grandchild survived")
        ok = run([sys.executable, "-c", "print('hi')"], 30, capture_output=True, text=True)
        if ok.stdout.strip() != "hi" or ok.returncode != 0:
            problems.append("a normal run did not return its output")
        import http.server
        import threading
        class Slow(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                self.send_response(200)
                self.send_header("Content-Length", "100000")
                self.end_headers()
                for _ in range(100):
                    self.wfile.write(b"x" * 1000)
                    self.wfile.flush()
                    time.sleep(0.1)
            def log_message(self, *args): pass
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Slow)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        url = f"http://127.0.0.1:{server.server_address[1]}/"
        started = time.monotonic()
        try:
            import io
            fetch(url, io.BytesIO(), total=2)
            problems.append("a download slower than its total limit was not stopped")
        except TimeoutError as expired:
            if url not in str(expired) or "2 s" not in str(expired):
                problems.append(f"download message does not name url and limit: {expired}")
            if time.monotonic() - started > 6:
                problems.append("the download limit took too long")
        server.shutdown()
        for p in problems:
            print("FAIL:", p)
        if not problems:
            print(f"ok: killed after {took:.1f} s with its child; message: {message[:90]}...")
        return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(selftest())
