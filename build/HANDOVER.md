# HANDOVER, lane 3038, row 968 (Sat 5 Dec 2026, 22:50). Written by lane 3038 at ~125k context.
Worktree C:\src\cone-wt-3038, branch lane-3038-row968. (build/HANDOVER.md is tracked on master, lane 1641's: restore it
with `git checkout origin/master -- build/HANDOVER.md` before any PR.) Scratch/lane folder C:\src\zz-lanes\3038.
Brief: Briefs\row-968.md (read the "Design chat Sat 28 Nov 22:3x" and "Sun 29 Nov 00:0x" sections: they rule). Prior
reports: Ruminations\row-968-report-2026-11-28.md (lane 1256), row-968-rework-report-2026-11-28.md (lane 1265).

## State found
- Row 958 (#?), 957, 984 (#1783) are on master (131e03ad1 at start). Row 1064 is merged but "Nothing is refused yet":
  a hand-declared `Sendable` is still not refused without `trust`, so the **Sendable exemption stays HELD** (brief,
  Sun 29 Nov item 2). Do not build it; if you count it, count it as a hypothetical extra column.
- Master moved a lot since lane 1256: rows 1066, 1205, 1207 added read-only closure-reference rules in reshape.c
  (`rcWalk` read-only branch: `rcIsClosureTrait`, `rcClosureBit`, `RefMarkSendable`, reshapeCallBody's `wt = at` for a
  closure called as receiver with `notes->sharedpath`). Another trait's read-only reference "stays unasked
  (Error.report's self.toText must compile)" (rcWalk comment). Read these before step 2 below.
- Merging lane 1256's branch conflicted in flowloan.c/flow.md/mem-shape.html, so I reset my branch to origin/master and
  applied lane 1256's code diff (`C:\src\zz-lanes\3038\lane1256.diff`, `git apply --3way`). Applied: flow.c (lone-call
  gate: the `k == 0 && FlagVDisp` skip removed in `flowGateLentAsk`), flowloan.c/.h (`loanShapeOwnStorage`),
  flowpath.c (`pwShapeCall`: `sk = ownrecv && meth && nargs>0 && (loanShapeOwnStorage(loan) || reshapeOwnerAbove(..))`,
  the old `FlagVDisp ||` skip gone), reshape.h comment, tests (`region_flow_owner_replace` +7 rejects,
  `region_owner_replace_success` + local trait object/closures). **flow.md and mem-shape.html NOT carried over** (I took
  master's): redo them: `lane1256.diff` has the paragraph and the example (`struct Job {step: Uni[fn()]}`), to rewrite for
  the final rule (local exemption; ShapeKeeping receiver exempt; read-only virtual receivers asked; Sendable held).
  `git status` shows the code changes staged/committed in the first commit of this branch.
- Compiler built: `build\x64-release\conec.exe` (this tree, with the diff above). The log is `build\build-3038-a.log`.
- Master baseline compiler copy: `C:\src\zz-lanes\3038\master-bin` (conec.exe, conestd.lib, conestd-cone).

## Running in the background when I stopped (check, do not duplicate)
1. Language suite with this tree's conec, through loaded-run: `build\suite-3038-2228.log` (and `.err`). Compare with
   the failures lane 1256 saw (closure_dynamic, closure_field_call, ref_owner_field, trait_vref_owner_nested,
   region_flow_owner_kinds, concurrency_* via iocore.cone Sink.give): those were the unexempted-virtual refusals.
2. Master-compiler ASan probes, output `C:\src\zz-lanes\3038\master-probes.log` (virtself_run, virtalone_run, closrun,
   closalone_run, virtro_run, selfown_run, skbehind_run, skro_run, skother_run, skclos_run, skok_run, trust_run,
   trusttrait_run, acth_run, chansend_run, roconc_run, selfcallee_run), via `runmaster.ps1`. Harness: `asanrun.ps1
   -Names a,b -Bin <bin dir> -Tag <tag>` in `C:\src\zz-lanes\3038` (probes in `p\`, copied from zz-lane1203/1256/1265;
   run it under `loaded-run.ps1 -LrBuild -LrLane 3038 pwsh -NoProfile -File ...`). First run is slow (builds its own
   congo home `home-<tag>`). If the processes are dead, rerun.

## Next steps (brief, in order)
1. Probes, ASan master vs this tree, for each of: virtself, virtalone, closrun, virtro, selfown_run, actshape (accepted),
   owned closure in a local's field (accepted), `sk*` (the ShapeKeeping hole: master has row 984's fix, `siStoredShaping`;
   check skbehind/skro/skother/skclos are now refused by master; brief: if still UAF, design chat writes a row and the
   exemption for ShapeKeeping is wrong for that case: stop and report), Sendable ones (acth, chansend, armutex: expect
   no UAF), trust_run (UAF on master: the held-Sendable reason).
2. Read-only virtual receivers (`self: &`, FlagVDisp, k == 0): ask them as the mutable ones, under the same exemptions
   (local storage; `+ ShapeKeeping` already exempt via `reshapeExempt`/`shapeKeepingCall`). Sketch: in
   `reshapeCallBody` (reshape.c ~1169) the `wt = at` for a virtual receiver is only for `MayWrite` self; do it for a
   read-only one too; in `rcWalk`'s read-only branch (reshape.c ~225) a read-only VirtRefTag that is the call's receiver
   (`type == rcRoot` and a receiver flag you add) and not `RefMarkShapeKeeping` should `rcFound(ReachVirtual |
   ReachBorrowed, ind | 8)` as the closure case does. Also the gate: `flowGateLentAsk`'s `reshapeReach(type, owner, 1)` on
   a lone `&` virtual receiver returns 0 today (same rcWalk branch), so the flow gate must trigger for it (the
   rework report's "for whoever resumes"). Add reject tests (virtro as a reject, lone-`&` gate) and an ASan probe.
   Use an env switch (temporary, remove before commit for PR) for counting columns: neither exemption / ShapeKeeping +
   local / + read-only.
3. Count, three columns, all packages' source and tests, pegasus3d `browser`, `guidebrowser`, `pegasus`, Cone Congo.
   Lane 1203's sweep scripts (`C:\src\zz-lane1203\sweep.ps1`, `check_all.py`, `tally`) are the model (check mode, `--check`
   per test); count unique `Error 1339/1425` sites. For remaining sites in iocore, actors, actorhttp, httpclient: say
   the receiver's type and whether "take it out, call it, put it back" (local-storage exemption) would serve.
4. **Migrate nothing, mark nothing.** Docs: `compiler/c/doc/phases/flow.md` (the "FlowGateShape ... lent" row says "or the
   lent argument is a virtual call's receiver, which the walk does not ask": fix), the paragraph near "A virtual call's
   receiver (FlagVDisp)" in flow.md ~line 2150, `doc/manual/mem-shape.html` (exemption; and correct "a read-only virtual
   reference can write nothing it reaches" where the hidden value holds a shared owner: grep mem-shape/doc/manual).
5. Finish: push the branch (no PR unless the count is small; with many new refusals it cannot merge: outcome `report`,
   report to `Ruminations\row-968-report-<date>.md`), result.json in `C:\src\zz-lanes\3038`.

## Judgement calls so far
- Restarted the branch from master + lane 1256's diff, instead of merging its branch (conflicts; docs redone).
- Sendable exemption not built (held).
