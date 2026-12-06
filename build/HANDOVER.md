# Row 1041 handover (lane 3072)

Brief: C:\Users\jondg\MyDrive\Incubator\Cone\Briefs\row-1041.md. Worktree C:\src\cone-wt-row1041, branch lane-3072-row1041,
head b6b0f8910719ca8324dffac1bafda26730cd6195 (pushed, no PR yet). Base master 4abaf56ee. Checkpoint: C:\src\zz-lane-checkpoints\lane-3072.md.

## Done
- narrow.patch did NOT apply (flowpath.c moved: row 1042 added `followed`/`parent`/`dsets` in `pwReachOwned`). Ported by hand:
  `pwFieldsAloneHold` (before `pwReachOwned`) and, in the `for k` loop, `root = ptype is RefTag && pwIsBorrowed(ptype) && !loanUniqAlias(base) ? lent : NULL`
  then after the row-1042 block: `if (id && loanShapeOwner(id) == NULL && pwFieldsAloneHold(root, found[k])) loanShapeOwnerSet(id, root, 1);`
  (so row 1042's owner, where set, is not overwritten).
- Compilers: build/base/conec.exe (master 4abaf56ee), build/new/conec.exe (patched). Built through loaded-run -LrBuild (build\cone-build.bat; do not write it with printf, backslashes get mangled).
- Probes (C:\src\zz-lane1271\probes, `conec --check --path=C:/src/cone-wt-row1041/packages`): accept_gen 4 x 1339 -> 0 (accepted);
  reject_ptr 26 x 1339 + 2 x 1426 = 28 unchanged (diagnostic lines identical base vs new); erased 2 unchanged (still refused);
  reject_gen 25 unchanged; lentshaping, mini, narrow_* unchanged; erased_sk: the 1339 at line 26 goes (1500 on the closure stays; base also gave 1013).
- Tests added: test/cases/collection/collection_flow_view_lent_other_struct_ok.cone (compile) and ..._reject.cone (28 diagnostics) + cases.toml entries. NOT YET RUN through run.py.
- Doc: compiler/c/doc/phases/flow.md paragraph "Narrowed by what can alias the container (row 1041)".
- ASan on the Linux server (linuxlock taken and released; load 0.2-1.7): files in C:\src\zz-lane3072-asan (drive.out has the log).
  Branch b6b0f89: runnable accept program zz3072_accept 5/5 clean; zz3072_ptr (reject_ptr's two_push, run) and zz3072_erased refused by the branch.
  Control (pre-1006 compiler 0cd86299d): zz3072_ptr and zz3072_erased each 5/5 heap-use-after-free. So the refused programs are real UAFs and the narrowing accepts only the clean ones.

## Left
1. Suite: `python test/run.py` with loaded-run -LrBuild -LrLane <N>, output `*> build\suite-<N>-<HHmm>.log` (a Tee pipe or a >10 min foreground timeout gets killed; use run_in_background with timeout 3000000). The machine was very loaded with gates (a suite that takes 15 s normally had run 20+ min at BelowNormal). Needs the two new tests to pass and counts to equal master's (no baseline recorded; run `build\base` is not suite-capable, so compare against failures only: any failure must be shown on master).
2. Package/pegasus3d count of newly accepted / newly refused: `python C:\src\zz-lane1247\checkall2.py C:\src\cone-wt-row1041 C:\src\cone-wt-row1041\build\base\conec.exe C:\src\cone-wt-row1041\build\new\conec.exe none`
   (the `none` stops it reading a stale only.txt). It caches per compiler in build\{base,new}\conec.exe.cache.jsonl, so it resumes. 2136 files; I killed it (my pid) at ~25 files done because under load it ran 1.5 files/min. Run it when the machine is quieter, possibly with `-LrBuild` dropped for normal priority if gates idle, or split. By construction the patch only gives more owners (narrower asks), so expect 0 newly refused.
   Then `pwsh C:\src\zz-cone-module-tools\pegasus-check.ps1 C:\src\cone-wt-row1041` (reports refusals against the stored list; a drop is not reported, compare the printed total with the stored list's count).
3. test_congo.py + Cone Congo (`python congo.py build` in tools\congo, then test_congo.py with CONGO_EXE) since the compiler changed; reach = everything (the session runs the full package gate).
4. Merge origin/master, rebuild, rerun suite; `git status --ignored test/ packages/`; PR (`gh pr create --base master`), body ends with the Claude Code line; report to Ruminations\row-1041-report-2026-12-06.md (brief says so).

## Judgement calls so far
- Patch ported by hand (not applied); owner set only where none is set already (`loanShapeOwner(id) == NULL`), so row 1042's `followed` path wins.
- erased_sk: lane 1271's marker variant; 1339 vanishes with the narrowing, 1500 on the lying closure still refuses (not in the brief; noted).
- Two new tests named collection_flow_view_lent_other_struct_{ok,reject}; the reject one pins reject_ptr's 28 diagnostics (copied from the probe).
- ASan positive control used 0cd86299d (pre-1006) as lane 1247 did, since 'refused programs cannot run' on the branch.
