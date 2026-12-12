# HANDOVER lane 4130 (row 1439), worktree C:/src/cone-wt-4130, branch lane-4130-congo-init, head 7a4322ed3
Done: Cone Congo got init, layout, run --example, the ngtcp2 hint (commands.cone, congo.cone, cache.cone, build.cone); 4 skips removed in test_congo.py.
Proof on clean master congo (built in C:/src/zz-lane4130/master/tools/congo): 4 tests FAIL, log build/logs/master-4.log.
Head: 4 tests OK, build/logs/head-4.log (Ran 4 OK) with CONGO_EXE=tools/congo/build/debug/congo.exe.
Left: (1) full test_congo under CONGO_EXE: started 02:00 as bg python (pid 38824) logging build/logs/head-full.log; at 03:09 129 tests done, no FAIL so far; look for "^Ran". If the process is gone, rerun: pwsh loaded-run -LrBuild -LrLane N pwsh -File build/t.ps1 head-full <exe> (no -k). Machine is saturated by other lanes' burners, so very slow.
(2) packages aio/regex/deflate with python congo and Cone congo: build/pk.ps1 <pkg> <tag> py|<exe>; build/allpk.ps1 does the rest (not started). Done so far: deflate py 21/21 (pk-deflate-py.log); regex py: dfa timed out at 180s under load (pk-regex-py.log), rerun when quiet; aio py not finished.
(3) merge origin/master, rebuild congo, rerun the 4 tests, push, gh pr create --base master, report with the checks table + result.json.
Notes: examplePackage returns an empty Package (name empty) for "listed"; layout pushes "--layout" into defines (cache.cone conecCommand skips -D for it) and disables the cache; --sanitize is not in Cone congo (not this row). README not compared (row's README-vs-congo.py list: none looked for).
