# Lane 5709 handover (row 1691, part 1 physics), successor of 5700
Worktree C:\src\cone-wt-5700, branch lane5700-physics-perf (pushed), head e81ec5dc43b1de6b8d5683a92b7c2e360552f900, base ae2490e508f2888105addfe20741021cfaebf0f8 (master at start). Scratch C:\src\zz-lane5709 (logs ct*.log, mut*.log; job\ = the VM job). Compiler: build\x64-release (official copy, no compiler change).

## Done and tested (rigidcollide 13/13, rigiddynamics 21/21 on commit 1698a1941: logs zz-lane5709\ct3-keep.log, ct4.log)
1. broadphase.cone: SweepAndPrune tree for queryRay/queryBox (TreeAfter 24 quiet queries, TreeMin 48 bodies); tests/bptree.cone+.out (7 checks); mutant "tree never visits a right child" FAILS it (zz-lane5709\mut-keep.log).
2. manifold.cone: closed-form box-sphere; tests/boxsphere.cone+.out (5 checks); mutant "normal sign flipped" FAILS it (mut-keep.log). It returns 1 point (generic gave a clipped result): a judgement call.
3. bvh.cone: bins as Arrays + prefix/suffix cost sweep (same cost values), edge flags in an open-addressed table (no Dict), build depth capped by median split below depth 40 (MaxBuildDepth); raycast.cone rayMesh on Array[usize,128] stack (no List per ray). Covered by existing meshcontacts/edgecontacts/queries tests (pass).
4. contact.cone warmStartContact takes `&w.cache[ci]` (was a 400-byte copy per contact per substep).
5. query.cone worldRayCast: rayCast limit = best.t once hit (e81ec5dc4; committed AFTER the 21/21 run; rigiddynamics test run on it is queued: zz-lane5709\ct5.log, check it says 21 passed).

## NOT yet done
- Timings: NO number measured yet. The timed request (job\vm-job.sh master head 7 rounds; rows meshbuild meshray mbox mhull wray ray narrow{boxsphere,boxbox,hull,capsule} pyramid heap pyramid1 heap1 vs rapier) is in zz-lane5709\timed-request.json; the dispatcher runs it and starts you with the output. Check outputs equal (runner prints same(master,head)); no within-bar row (boxbox, hull, capsule, mhull?) >3% slower. pyramid1/heap1 = same scenes with substeps 1, relax 1: the equal-settings run (separates policy from code); harness job\phybench.cone is the 1674 one plus that mode.
- Compiler suite (python test/run.py via loaded-run -LrCores 2), not run. `congo test` of the two packages is done as above.
- Solver (brief 4): solve() in world.cone:1186 sweeps `active` serially, there are NO coloured batches in the code; a batched SoA solver means building colouring first: more than one lane. Policy: 4 substeps + relax, 2 normal passes per visit, versus rapier's 1 substep, 4 iterations. Decide from the pyramid1/heap1 rows. Public settings/behaviour must not change (ask design chat). Only the by-reference warm start is done.
- If wray is still over 1.5x rapier: queryRay allocs `var ids = List[u32]()` per call in worldRayCast (query.cone:65); a reusable scratch needs an internal field.
- Then PR: table before/after (medians, spreads, CPU load) for all over-the-bar rows; checks table in result.json (logs: ct3-keep.log, ct4.log, ct5.log, mut-keep.log, VM output); `left` for the solver parts and anything missed targets.
- Quality pass (quality-pass.md) before the final hand back.
Tool notes: loaded-run turns wait 10-30 min: batch runs in ONE call (ct3.ps1 <pkg> [bless tests], mut.ps1 for mutants). The shell hook blocks sed -i / python open(...,'w'): use the Edit tool.
