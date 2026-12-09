# Lane 3435 HANDOVER, row 1112 (read lane-3412.md for step 0 + design; lane-3419.md)
Worktree C:\src\cone-wt-3412, branch row-1112-3412 (pushed, head 128f985be, no PR yet). Scratch C:\src\zz-lane3435, C:\src\zz-lane3419.

## Results so far (all vs master conec C:\src\cone\build\x64-release, same base 5151cafd6)
- Suite: 3096 pass, 1 FAIL enum_tagonly_is (link, 201s under load); passes alone (build\enum-3435.log, 822s). Log build\suite-3419-full.log.
- Suite diagnostics differential (zz-lane3419\diff.py, 1130 programs x usual/--allmethods): 0 differing (diff-a.txt).
- Packages `congo check` master vs lazy (zz-lane3419\pkgdiff.ps1): 182 packages, 182 identical, 0 differing (pkgdiff-result.txt).
- Measures (zz-lane3435\out.txt, measure.ps1, runm.ps1; 2 rounds; includes from peg-master built by master compiler):
  server-imports peak WS 609/608 -> 595/592 MB, arena 501 -> 495 MiB; pegasus main unit round 1: 1078 -> 1061 MB, 774 -> 768 MiB
  (pegasus round 2 pending in out.txt). LLVM defines (srv, preir) 4529 -> 4114. MUCH SMALLER than the experiment (582->487 MB,
  4336->2463 fns). Remaining generated glue: ~1400 _drop_, ~770 final, ~335 Msg functions = lifecycle (H5) of actor message/state
  types, not bodies. Worth telling design chat: H4 as bodies-only gives ~2.5%; the experiment skipped more (probably actor types'
  lifecycle glue). Decide whether to go further or ship as is.
- Fixture test via conebuild with an actor package abandoned (no precedent, `import actors` needs a build-description path).
## Left
1. bpeg-lazy.txt (zz-lane3435; background bpeg-all.ps1 building pegasus with the lazy compiler) must finish: compare its Error/Warning
   lines to bpeg-master.txt (ignore paths peg-master/peg-lazy); also browser, guidebrowser builds not done (pegasus only).
2. Mutant: in siBodyReady remove the demand, rebuild (only after bpeg-lazy finishes: it uses the worktree conec), run actor tests
   (concurrency_*, python test/run.py concurrency) and a package test to see which fails; if none fails, say so.
3. A pinned test (suite) that imports an actor from a package: none exists; find one (packages tests with actors pass via congo test).
4. Run test_congo.py, Cone Congo; congo test of packages with actors are the session's gate (FULL).
5. PR (base master), report with the numbers above, judgement calls (actor-gen methods deferred too; optional warnings/trust report eager;
   body on demand, no new summary).
