# HANDOVER lane 3073 (row 897) -> successor

Worktree C:/src/cone-wt-row897, branch row-897-lock-refway, base origin/master 4abaf56ee. Read the brief
(Briefs/row-897.md) and the protocol, then this.

## Done (committed in the branch head)
- Fix: compiler/c/ir/flowloan.c, new static `loanHoldsUniqMutOffLock` (before `loanShapeRefView`): like
  `loanHoldsUniqMut` but a uniq/frozen near loan whose place var is a lock guard (hidden local of Ref type with
  `permHeldKind` perm; same test as flowpath.c `pwIsGuard`) is not counted. `loanShapeRefView` calls it, so a view
  through `&mut *o` guard is no longer `refway`/marked; it takes the `else l->refcont = container` path as the `&*o` view does.
- Tests: `collection_store_uni_held_shared_success` (`locked` now `&mut *o`, plus `lockedRead`, `lockedBoth` run from main,
  `.out` gets `16` = 7+7+2 pushes, hand-checked); new reject scenario `collection_flow_lock_guard_view`
  (4 x ErrorFrozen, cases.toml entry appended at the end, diagnostics = 4).
- Docs: compiler/c/doc/phases/flow.md (two passages: ~985 and ~2794) updated. Manual sentence in mem-shape.html:575 already
  says it; no change needed.
- Results with the fix (all pass): `collection_flow_lock_guard_view`, `collection_flow_store_ref_second_name`,
  `collection_flow_store_uni_held_shared` (reject), `collection_store_uni_held_shared_success` and
  `collection_store_ref_second_name_success` (run). Log build/coll-3073-0912.log, build/coll-3073-0925.log.
- Probe table (C:/src/zz-row897/p, cmp.sh; base = baseline conec at C:/src/zz-row897/base/conec.exe):
  newly accepted only: s1 (`*k = lst()`, was 1426), s2 (`k.clear()`), s3 (`w=&mut *k; w.push`), s7 (`(**k).push` through a
  `&mut &uni List` parameter k — NOTE see Question below), ok.cone (the brief's program, was 1339).
  Still refused (same code as base): u1 `**g = ..`, u2 `*g = ..`, u6, u7 (still 1168; base also gave 1339), u8, s5, s6 (`g.push`), bad.cone (`(**g).push`) = 1168.
  s4 (`let x = &**g; let v = &x[0]; k.push`) is 1339 on both: a still-false refusal, via another path; out of scope, report.
  u3/u4/u5/bad2 (a second guard `&mut *o`/`&mut *o2` then push, while v live): accepted on base AND fix (pre-existing; a re-lock is a
  deadlock, not memory unsafety; report as noticed).
- ASan (assumption A, accepted forms): C:/src/zz-row897/asan/asanok.cone, run through asan.py (my copy; added synchronization.lib):
  the brief's program and a used-then-pushed-through-the-guard form run clean, output 7 / 1 / 11 (hand-checked), exit 0.
  Compiled with the fixed conec; `congo run asanok.cone` also prints 7 1 11.

## Question to check before the PR (assumption A/B)
s7 newly accepted: `k: &mut &uni List[i32]` and `(**k).push(1)` while a lock-guard view `v` is live. Is that sound? `k`'s `&uni`
cannot point at the list behind the lock's `&uni` (two `&uni` to one list are impossible), so it should be. If you doubt it,
ASan it, or stop and ask design chat per the brief.

## Left
1. Full language suite with the fix: `pwsh -NoProfile -File C:\src\zz-cone-module-tools\loaded-run.ps1 -LrBuild -LrLane 3073 build\suite.bat`
   (build\suite.bat sets VS env + `--compile-timeout 300 -j 4`; without VS env the run tests skip, and with the default 20 s
   compile timeout the loaded machine fails ~41 tests: 2910 scenarios, 41 failed from "compiler timed out after 20s" in the baseline
   attempt, build/suite-3073-base.log). A fix run was started in the background (build/suite-3073-fix.log): it may have been
   killed with the lane; check its tail, re-run if it has no summary line. Run it with `Tee-Object`/`*>` to a NEW log file
   per run. Baseline for comparison needs the same flags: `build\suite.bat --allow-stale --conec C:\src\zz-row897\base\conec.exe --conestd C:\src\zz-row897\base\conestd.lib`
   (conec in the worktree build dir is the FIX build; the base copy is the baseline).
2. B: newly-refused count: `pwsh C:\src\zz-row897\count.ps1 fix` (copies the build compiler, runs check_all.py over the Cone Congo and
   all package tests/examples with --check, then pegasus-check.ps1). Expect 0 errors (baseline 1804 programs checked, 177 packages, 0 failed
   in lane 1147's run). Run it in the background with a long timeout (one run is long).
3. Matrix: `python C:\src\zz-row897\matrix.py` (paths already set: master and h881 = baseline, merged = worktree build). The original has no lock
   forms, so also add lock ways or state that it shows zero change (nothing there reads through a lock); report "nothing refused by master accepted
   except the lock family" from the probe table above plus the matrix result.
4. Mutant: temporarily change `loanHoldsUniqMutOffLock(held)` back to `loanHoldsUniqMut(held)` in `loanShapeRefView`, rebuild
   (`loaded-run.ps1 -LrBuild -LrLane 3073 build\cone-build.bat`, run from PowerShell), run
   `build\suite.bat collection_store_uni_held_shared_success` -> expect it to fail with 1339 (compile error); then restore and rebuild. Do the
   mutant LAST, after steps 1-3 (the build dir's conec.exe is shared by them).
5. `test_congo.py`, the Cone Congo (`python congo.py build` in tools\congo, then `test_congo.py` with CONGO_EXE) — the compiler changed; the packages gate is
   FULL = the session's (list that reach in the report).
6. `git fetch origin`, merge origin/master, rebuild, re-run collection tests, `git status --ignored test/ packages/`, commit
   (message ends `Co-Authored-By: Claude Sonnet 5.5 <noreply@anthropic.com>`), push, `gh pr create --base master` (body ends with
   the Claude Code line); report must contain A (ASan, probe table), B (count, matrix), phase start/end times (started 08:30, fix built ~09:05,
   ASan done 09:35), CPU load: the machine ran a gate (gate-train, gate-test) beside every run; nothing timed.
7. Write C:/src/zz-lanes/3073/result.json (see protocol, "Result file").

## Judgement calls so far
- Exempt on the loan's place var being a lock guard, only near (non-`LoanFar`) loans, mirroring `pwWayWritten`; `loanHoldsUniqMut` (also used at
  flowpath.c:3531) left unchanged, so nothing else moves.
- New reject test name `collection_flow_lock_guard_view` (the brief named none).
- Added `lockedRead` and `lockedBoth` to the success test: the `&*o` form stays covered and the program is run.
