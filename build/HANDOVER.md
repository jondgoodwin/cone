# Row 1463 (lane 4314) HANDOVER: `congo update` in the Cone Congo
Worktree C:/src/cone-wt-4314, branch lane4314-1463 (base 7aebd52aa). Build env for congo.py/congo: copy of conec in build/x64-release (done, touched);
set CONEC/CONESTD/CONE_DEPS=C:\src\cone\deps as in protocol. Build Cone Congo: `cd tools/congo; python congo.py build` through loaded-run.ps1 -LrBuild -LrLane <N>
(then `build\debug\congo.exe build` rebuilds itself; it renames itself to .old).
## Done
- test_congo.py: CongoUpdate un-skipped under CONGO_EXE (update() runs <install>/bin/congo.exe; make_tree copies CONGO_EXE to bin/congo.exe on Windows);
  killed-while-unpacking (Python hook) skipped under CONGO_EXE; new test_the_cone_congo_clears_a_killed_run (leftover Cone.update + lock held via ctypes CreateFileW share 0).
- Prove-first: master Congo fails 15 of 18 (invalid choice 'update'): build/update-master-4314.log (command: `$env:CONGO_EXE=...build\debug\congo.exe; python test_congo.py CongoUpdate` in tools/congo).
- tools/congo/src/update.cone WRITTEN, NEVER COMPILED (expect syntax/API errors to fix). Design: install found from exe upward (VERSION + bin/conec.exe); lock = CreateFileA share 0 on <install>.lock;
  https via curl.exe (no TLS lib in congo), file:// and folder sites via fs; .zip only (Congo is Windows only); archive must hold bin/conec.exe + bin/congo.exe or bin/congo.cmd (not congo.py).
## Left
1. Wire into src/congo.cone: `import zipfile;`; add "update" to command list/choices message/usage/help/topHelp (help text: "bring this installed Cone to the newest release"; --check "say what is installed and what is newest, and change nothing"; --rollback "go back to the release the last update replaced"); flags --check/--rollback mutually exclusive (argparse: "argument --rollback: not allowed with argument --check"); most=0 positionals; call cmdUpdate(check, rollback). Add update.cone to header-comment file list and the congo.cone `congo update` line.
2. Compile (fix update.cone errors; likely spots: `None[Release]` returns, `&Path.from("")` temp borrow, `cat(...).view()` temporaries passed to say, `s.contains`, `String.startsWith(cat(..).view())`, `CloseHandle(held);` discarding result (use `_ =`), `var entry` unused, `let latest ... var out = latest`).
3. Run `python test_congo.py CongoUpdate` with CONGO_EXE (log on head, via loaded-run), plus the whole `test_congo.py` with CONGO_EXE (compare to baseline: run on master exe first for counts) and default (congo.py) run.
4. README: replace "(`congo update` is in `congo.py` only so far...)" paragraph (tools/congo/README.md ~line 1367) and any 'update' only-in-congo.py lists; congo.cone header.
5. Merge origin/master, rerun, push, PR, report `Ruminations\row-1463-report-2026-12-13.md`, result.json checks (table of command/log/result).
## Judgement calls so far
curl for https; zip only; archive needn't hold congo.py; hidden Python-hook test replaced by a Cone-twin test.
