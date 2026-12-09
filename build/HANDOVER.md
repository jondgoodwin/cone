# Lane 3469 (row 926) HANDOVER, written at ~120k context

Worktree C:/src/cone-wt-3469, branch lane-3469-row926, base origin/master 5151cafd6 (row 924 is in). Never `git stash`.
NOTE: the worktree add was interrupted once; I restored the missing test files with `git ls-files -d | git checkout --`. `git status` should show only my edits. Git is slow here (minutes): run git in background if needed.

## Done (committed as WIP)
Compiler:
- compiler/c/ir/stmt/module.h: ModuleNode.mainretfn; module.c: modMainReturnedFind(mod) (called from modLifecycle) finds fn `mainReturned` in the module named "actors" (no params, void), modLifecycleCone(fn), sets mod->mainretfn. Own lookup, not actorRuntimeNames.
- compiler/c/genllvm/genllvm.c genlStitch: for the final (which==1), right after the cone.live cmpxchg and before the first module final, calls each module's mainretfn (genlGloFnName if llvmvar NULL).
Runtime (packages/actors/src):
- actors.cone: `pub fn mainReturned()` (doc: only compiler calls), endState/endAbandoned atomics (init in init()), consts endRunning/endMarked/endEnding; waitQuiet latches endMarked->endEnding after a successful (not gate-shut) quiet; Reply.final calls abandonedAwait() when meta&replyOp and (to!=0 || cell!=0) [still owes an answer: spend() clears both] and not marked under; awaitsPendingNow adds endAbandoned; Stats.awaitsPending doc line updated.
- orCancelledOp once: the operation under it is started with `inner.id = replyUnder (1u64)` (orcancelled.cone orRunAwaitable, only when `twice`); a cell reply (to==0) has no use for `id`, so id==1 on a to==0 reply marks "operation under an orCancelledOp": Reply.final does not count it; the await's own envelope (dropped in OrCell.final, state Open/Gone) is the one counted. meta flag bits all taken, hence id. Known limit: with an await inside a cancel group, the OrCell may live until the group dies, so its envelope's count could come late (left open / window).
- NOT YET COMPILED OR RUN. Possible compile slips: Atomic API (storeOrdered/loadOrdered/addOrdered with MemOrder.SeqCst exist in core), `var inner` then `inner.id = ...`, `if cond {..}` style.

## Running / next
1. A compiler build was started in background (loaded-run -LrBuild -LrLane 3469 build\cone-build.bat, log build\cmakebuild-3469-1.log) from PowerShell; check build\x64-release\conec.exe exists and is newer than the edits, else re-run it (note: it started BEFORE the worktree test files were restored, harmless). Also baseline probes on master were started: log C:/src/zz-lane3469p/base-table.log (script C:/src/zz-lane3469p/probes.ps1 -Modes ... -Tree <tree> -Tag <tag>; probe source C:/src/zz-lane3469p/probe.cone, copy of lane 1176's probeI.cone without its instrumented root final). Check that log has all 14 rows (aio,fetch,connreq,srvnext,routednext,mixed,orfetch,orsleep,immediate,idleserver,idleclient,routedidle,got,gotheld); if the run died, re-run via loaded-run.ps1 -LrBuild -LrLane 3469 pwsh -NoProfile -File C:/src/zz-lane3469p/probes.ps1 ... -Tree C:\src\cone -Tag base.
2. After the build: run the same table with -Tree C:\src\cone-wt-3469 -Tag after (expect: fetch 1, connreq 1, srvnext 1, routednext 2, mixed 2 (3 once in 7), orfetch 1, orsleep 1, immediate nothing, aio 1).
3. Mutant: temporarily comment the `mainretfn` call loop in genlStitch (rebuild), fetch must read nothing again; record, then restore. (Or build mutant in a copy; but a rebuild of the worktree is the simple way.)
4. Tests: test/cases/... a `run` scenario group for actors/aio? Look at existing tests in packages/actorhttp/tests (e.g. `ending`, `exitrequest` from 1176's report) and add package tests: fetch alone at main's return (stderr line reads 1); main returns at once with dropped replies (nothing); orfetch reads 1. Avoid "accept and fetch". Find how a test pins stderr/exit line (see packages/aio tests with `ended with`, `pendingline`). Also a compiler suite case if there is a natural one (test/run.py group for init/final lifecycle: finalAll calls mainReturned only with actors package).
5. Docs: compiler/c/doc/nodes/module.md ("Init and final", ~line 2265-2280) and phases/generation.md (~86-102, 2991 table) get the new line: the stitched final calls the actors package's `mainReturned` first, found by modMainReturnedFind; actors README/header comment (AWAITING / THE PROGRAM'S END in aio header?) mention.
6. Gate: FULL (compiler + actors): run language suite (python test/run.py --build ... logs to build\suite-3469-HHmm.log), test_congo.py, Cone Congo, congo test for actors, aio, actorhttp (only those touched; the rest of full package run is the session's). Baseline suite counts first on master's conec (C:\src\cone\build\x64-release) if needed.
7. Finish: merge origin/master, push, `gh pr create --base master`, body incl. table before/after, orCancelledOp mechanism (id mark above), compiler note line, phase start/end times (phase times: started ~03:2x local 9 Dec; first edits done ~03:50), left-open items: routed server extra 1 (row 863), window between latch and aio's count, root final that abandons before any quiet. Write C:/src/zz-lanes/3469/result.json.

## Judgement calls so far
- Function name `mainReturned` (brief says "one new pub function", no name given).
- Marker for orCancelledOp: `Reply.id = 1` on the operation's future reply (to==0).
- Found by module name "actors" (as actor.c:58 does for its checks).
- Counting all op replies (also actors.start futures) that die unanswered, matching awaitsPending's own notion.

## Update: the background compiler build was stopped at its time limit (task bbiz6r3kd killed). Treat it as not built: re-run `loaded-run.ps1 -LrBuild -LrLane 3469 build\cone-build.bat` from PowerShell with run_in_background and a long timeout, and check build\x64-release\conec.exe afterwards.
Update 2: the baseline probe table on master finished: C:/src/zz-lane3469p/base-table.log (14 rows; check it is complete before relying on it).
Update 3: CORRECTION: the baseline table did NOT work: every row is "congo: error: could not compile probe". See C:/src/zz-lane3469p/err-base-aio.txt for the compile error (likely the probe source, or running congo from the zz-lane3469p folder with no package path). Fix the probe, then re-run the baseline.
