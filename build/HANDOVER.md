# Row 1433 handover (lane 4117 -> successor)
Worktree C:\src\cone-wt-4105, branch lane4105-nondet. Head = commit with the fix, merged with origin/master (git log -1). Compiler build for head: build/x64-r6/conec.exe (built 01:32 on 12 Dec after the merge).
## CAUSE (done)
FlowState.narrowname (compiler/c/ir/flow.h) was never initialised by flowStateInit (flow.c). fndcl.c ~832 `if (fstate.narrowname && fstate.gate) fstate.gate |= FlowGateShape;` read stack garbage (value 50 seen in good runs; zero in ~0.3-0.6% of compiles). When zero, writeBytes/putByte/... were not gated FlowGateShape, so shapeDemandCallees(fn) (fndcl.c ~851) was skipped for them, so the bodies of List[i32].push etc. were not typed when paramHeld's loan walk ran; shapeParamReshapes(bm) came out SiPending, flowpath.c ~4362 withheld the 1339 verdict and set flowShapeRetry; fndcl.c ~863 only re-queues the walk when errors == errorsOnEntry, but the walk had already reported ErrorFrozen, so the 1339 was lost. Evidence: traces (build/*.txt badq/bads/badt files vs sgood.txt/tgood.txt): bad runs have no "shapeDemandCallees" reach after "flowfn writeBytes"; "TRACE gate writeBytes gate=28" with narrow=50 in good vs gate=8 in bad.
Initialising to 0 alone made 1339 ALWAYS missing (5000/5000, build/logs/head-repeat-quiet.log): so garbage was de facto nonzero. FIX applied (judgement call): fndcl.c `if (fstate.gate) fstate.gate |= FlowGateShape;` and the narrowname field + its 3 assignments removed (flow.h, flow.c). Keeps what 99.4% of compiles did.
Remaining hole (NOT fixed, report it): fndcl.c ~863 retry skipped when the first walk already reported errors, so a withheld verdict is lost then (would duplicate diagnostics: errorMsg has no dedup).
## Proofs
- master fails: build/logs/master-repeat.log (python test/repeat_compile.py --conec C:/src/cone/build/x64-release/conec.exe -n 1000 --par 4: 3 of 1000 miss 1339, 7 diagnostics).
- pre-merge head quiet 5000: build/logs/head-repeat-quiet2.log: 0 differ.
- init-only mutant (narrowname=0): build/logs/head-repeat-quiet.log 5000 differ.
## Running (detached, build/chain.sh, via loaded-run; started 01:32)
repeat quiet 5000 -> build/logs/head-repeat-quiet3.log; under 24 burners (build/underload.ps1) -> head-repeat-load.log; language suite python test/run.py --conec build/x64-r6/conec.exe -> head-suite.log; build/logs/chain-done.txt appears at the end. Each starts only after gate/timing windows clear (gate wait up to 1h). Do not start duplicates.
## Left
1. Wait for chain (poll chain-done.txt, <4 min per wait). Read the 3 logs. If a repeat shows misses, investigate.
2. Baseline suite on master (python test/run.py with C:/src/cone/build/x64-release/conec.exe, loaded-run -LrBuild) for before/after counts. Not run yet.
3. Write Ruminations\row-1433-report-2026-12-11.md, push, gh pr create --base master (do not merge), result.json, final report with checks table. Reach FULL (compiler); test/repeat_compile.py is a new script (1000 compiles, ~8 min), not registered in run.py.

## Lane 4140 note (01:58 12 Dec)
Chain (pids bash 13716/18264) alive, still waiting on gate-train 31156 (wait expires 02:32, then runs beside it). Do not start duplicates. Poll `build/logs/chain-done.txt`; logs head-repeat-quiet3.log, head-repeat-load.log, head-suite.log. Nothing else done by 4140. Baseline master suite still to run.
