# Lane 3067 handover (row 1163)
Worktree C:/src/cone-wt-3067, branch lane-3067-uni-borrow, head 903a3a85c (prototype commit, on base e061e23b5 = master). Probes: C:/src/zz-lanes/3067/p (k4, k4ok, k4b, k4bok, k4d, k4e). Windows probe script build/probe.ps1 <file> (runs a probe through congo with this worktree's conec).

## Findings (ASan, linuxq-lock + ~/zz-sanitize.sh asan, master e061e23b5, server load 0.2-0.4, lock released, server folders deleted)
- Positive control: heap-use-after-free 3/3.
- k4 (the brief's probe: direct `Uni[i32]` field before Peek, `b.p.r = &*b.u`): CLEAN 3/3, prints 41. NOT a bug: genlStructDrop (genlalloc.c:218-262) releases fields that finalize first (field order), then owning-ref fields directly held (Uni) AFTER all finals. Brief's "ordered-death" premise is wrong for a direct Uni field. k4ok (swapped): clean 3/3.
- REAL BUG: Uni nested inside another field: k4b (`struct Wrap{u:Uni[i32]}`, `Both{w:Wrap; p:Peek}`, `b.p.r=&*b.w.u`) and k4d (tuple field `(Uni[i32],i32)`, `&*b.t.0`): accepted by master, ASan heap-use-after-free 3/3 each (Windows prints garbage). k4bok (Peek field first) clean 3/3. Wrap's drop frees u during the finals phase, before p.final.

## Fix (prototype built, committed): 2 edits, ~10 lines of C
1. flowloan.c loanOwnPlace: also true when `l->place.ownertype != NULL && !l->place.owned` (a borrow through a Uni, not an Rc).
2. shapeinfer.c siDeathStruct: walk fields in two passes, non-owning-ref fields first then owning-ref fields (matches genlStructDrop); otherwise the one-line change falsely refuses k4.
Result on Windows with the rebuilt conec: k4, k4bok, k4e accepted (run prints 41/41/7); k4b, k4d refused Error 1339 "into its own storage".
Known imprecision (conservative, can only refuse more): the own-place walk ignores WHICH field holds the owner (any region free earlier than a reader counts); Uni[T] death models free before T's death (generation does T's final first).
Tests added: test/cases/collection/collection_flow_release_order_owner.cone (reject, diagnostics = 2, cases.toml entry), collection_release_order_owner_success.cone/.out (run; output hand-checked: deaths p(44), s(42), d(41) -> "444241"). Docs edited: compiler/c/doc/phases/flow.md (2 places), doc/manual/mem-shape.html.

## Left to do
- Full language suite: `python test/run.py` (through loaded-run.ps1 -LrBuild -LrLane 3067). Two attempts were stuck waiting in loaded-run (machine loaded, empty log); a background run to build/suite-3067-c.log may still be going: check it, or start `... -LrBuild -LrLane 3067 python test/run.py *> build\suite-3067-d.log` in the background with a long timeout. Compare failures to master (e061e23b5) before blaming the change; the 4 release-order scenarios (collection_flow_release_order, _owner, collection_release_order_success, _owner_success) are the ones to see pass.
- Also run congo test for packages that put a Uni in a struct beside a Peek-like field? (reach is "everything": compiler change, so the session runs test_congo.py, Cone Congo and the full package run.)
- Then: git fetch/merge origin/master, push, `gh pr create --base master` (body ends with the Claude Code line), report. The server has the master hash built; linux run not needed for the fix (ASan already done on master).
- Judgement calls: fix is a safety fix to flow analysis (semantics change: previously accepted programs are refused) - the standing rule says stop-and-report for a semantics change; the brief asks "the fix's shape and size", so I built it as a prototype and did not open a PR.

## Suite result (added after handover; log build/suite-3067-c.log, 758 s, machine loaded beside a gate)
`2912 scenarios, 3067 runs: 1619 passed, 1331 skipped, 117 FAILED`. NOT a clean verdict:
- 1331 skipped = every `run` scenario ("not linked: no Microsoft link.exe in the Visual Studio environment": the run came from a shell without the VS environment). So collection_release_order_owner_success and collection_release_order_success did NOT run. Re-run from a VS environment (wrap in vcvars64.bat as build/cone-build.bat does) or via `--build`.
- 117 failures: 114 are "compiler timed out after 20s" (load), the other 3 are include-link `.conebuild` scenarios (collection_arena_held_rc_link, meta_shapekeeping_lends_include, meta_text_interp_include) and concurrency_await_manual/reply[release]: not looked at, probably the same timeouts. Re-run just the failed names alone, and on master for any that still fail.
- Passed: collection_flow_release_order (1478 ms) and collection_flow_release_order_owner (the new reject scenario). No reject-scenario failure other than timeouts is visible.
