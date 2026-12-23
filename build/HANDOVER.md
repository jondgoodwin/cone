# HANDOVER, lane 6036 (row 1714 part B, successor of 6013), written at ~120k context

Worktree C:\src\cone-wt-5995, branch lane-5995-unseen-recv, PR #2684 open (body = build/prbody2.md, already posted). Code head: 3e124b91.
Helpers (build/, git-ignored): `bash build/lr13.sh build/run6.ps1 <pkg> "<congo args>" <tag>` (loaded-run lane 6013 inside; fine), suite: `pwsh -NoProfile -File C:/src/factory/tools/loaded-run.ps1 -LrLane 6036 -LrCores 2 pwsh -NoProfile -File build/suite36.ps1`. Run long jobs with run_in_background and poll in loops under 4 min.
NEVER an in-place sed or a python file write (a hook blocks them; files are CRLF): use Edit/Write. build/x64-release is current for the code head (rebuilt after the comment edits).

## Done by 6036
- Prove-first (master compiler 2516e8a33: 11/11 fail), mutant build/x64-mut, new test concurrency_async_frame_rc, sqlite `_ =` fix, comment/doc fixes, sweep lines, suite 3285 pass 0 failed (build/suite-6036.log), PR body, result.json (checks table written, but its logs are older than commit 3e124b91).
- Quality agent ran once (asks.json at 6e8814df); findings fixed or answered (driver.cone borrowUniAt repetition is pre-existing on master; no test_congo.py log).

## NOT done: the Stop hook (handback.py) wants these logs rerun AFTER the last code commit 3e124b91 (new log names; update the "log" fields in result.json)
1. The 12 tests on head: `python test/run.py $(cat build/p1tests.txt)` -> build/p1-head3-6036.log (all 12 pass).
2. Mutant: edit `int reshapeAskVirtualRecv = 1;` to 0 in compiler/c/ir/reshape.c (Edit tool), build with build/mut-build.bat through loaded-run -LrBuild from PowerShell, REVERT the edit (git checkout the file), then `python test/run.py --allow-stale --conec build/x64-mut/conec.exe --conestd build/x64-release/conestd.lib $(cat build/p1tests.txt)` -> build/p1-mutant2-6036.log (12 fail).
3. congo test httpconn, httpclient, actorhttp, h3driver (tag 36t) -> build/r6-<pkg>-36t.log.
4. Sweep: copy build/sweep13.sh to build/sweep36b.sh without its wait-for-SUITEDONE line, tag 36s, a new sum file (189 packages, about 25 min).
5. The as-&uni grep once more at the end -> build/asuni-6036.log (empty now).
6. pegasus3d: `pwsh -NoProfile -File C:/src/factory/tools/loaded-run.ps1 -LrLane 6036 -LrCores 2 pwsh -NoProfile -File C:/src/zz-lanes/6013/check-tree.ps1 -snap C:/src/cone-wt-5995 -tree C:/src/pegasus3d-wt-5995 -tag p36 -pkgs 'browser,guidebrowser,pegasus,accounts,accountservice,pegasuscore,pegasusserver,worldstore,secretstore,mailsend,codegen,conescript,detmath,islandbake,islanddraw,jose,noiseprotocol,partbuild,vkeys,worldjournal'` -> C:\src\zz-lanes\6013\summary.txt (expect accounts/accountservice 15 errors at accounts.cone:1503, guidebrowser 1011).
7. Then the quality agent again ("Load and perform C:/Users/jondg/.claude/scripts/check-asks.md. Lane folder: C:\src\zz-lanes\6036. Worktree: C:\src\cone-wt-5995."), fix, rewrite result.json (outcome pr, pr 2684, head = git head, same left), final report.
Left (unchanged): closure-body call accounts.cone:1503 (design), marker side rows 1105/1106/1125, guidebrowser recheck, ASan (Linux only).
