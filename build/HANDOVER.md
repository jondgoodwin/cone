# Lane 5990 (row 1716, physics part 1b) HANDOVER, third builder (successor of 5989, 5984)

Worktree C:\src\cone-wt-5990, branch lane5990-physics-1b (from lane5989-physics-1b at 7346ed120; base master dd526a674 = #2640 merged). Compiler copied into build\x64-release.
The older worktree C:\src\cone-wt-5989 (branch lane5989-physics-1b) is frozen at 7346ed120; use it only as the "before" build if needed.
Also read C:\src\cone-wt-5989\build\HANDOVER.md (rays: what was found, how the harness runs) and C:\src\cone-wt-5984\build\HANDOVER.md.

## Scripts (C:\src\zz-lane5989\), every one through: pwsh -NoProfile -File C:/src/factory/tools/loaded-run.ps1 -LrLane 5990 -LrCores 2 pwsh -NoProfile -File <script> <args>
 - run.ps1 <pkg> <congo args>: runs congo in $env:WT\packages\<pkg> (default WT = cone-wt-5989; SET $env:WT = 'C:\src\cone-wt-5990' first).
 - cyc5.ps1 <wt> <newname> <rounds> <otherNames,..> <modes..>: NEW, written this lane, NOT YET RUN. Builds phybench and physbench (examples\physbench.cone is a copy of C:\src\zz-pkgsweep-1673\cone\physbench.cone, untracked: do NOT commit it) from the worktree, saves <newname>-phy.exe and <newname>-pb.exe, times every mode interleaved against the named others. phybench modes: pyramid heap ray rayb narrow; physbench modes: meshbuild meshray mbox mhull wray. The others are named without suffix: base (base-phy.exe exists; base-pb.exe does NOT: build master's physbench: make a worktree of origin/master, copy examples\physbench.cone in, build with run.ps1 and save as base-pb.exe), leaf4 (head of 5989 after rays, phy only; its exe is C:\src\zz-lane5989\leaf4.exe: rename it leaf4-phy.exe to use with cyc5).
 - cyc3.ps1 (old form, exes named <name>.exe): lane 5990 queued a run of it for cone-wt-5989 (head 7346ed1: minf/maxf only); it will be stopped when this lane ends, so it never ran.
 - The turnstile was held by lane 5445's quiet run (20 cores) from 10:53; my first request waited 20+ minutes and the 10-minute background limit killed it. Submit with run_in_background and timeout 7200000, and wait inside tool calls under 4 minutes.
 - No `sed -i`, no python write-open in this environment (a hook blocks them): use the Edit tool or `cat >>`.

## Done on the branch (rays, 5989): 7f73e1e83, 8c5db46dc, b01de6aaa, local ray 19.5 -> ~11 ms (VM figure not measured).
## Done this lane, commit 7346ed120 (measured NOT yet)
 - minf/maxf (private, common.cone) in contact.cone's solveContact and applyRestitution; vmin/vmax (private, batch.cone) in solveBatch. Reason: f32.min/max are IEEE minimum/maximum, ten instructions each.
## Uncommitted-at-write, then committed on top (see git log): 
 - batch.cone: solveBatch split into solveNormal (returns NormalOut{v, sumN}) and solveFriction; solveNormal reads inertia and the bias/mass/imp scales from the rows where used, not up front (fewer vectors alive; the arithmetic order is unchanged so the batchedsolve last-bit test should hold). NOT yet compiled: first compile may show syntax errors (I used struct constructor `NormalOut(Vel(...), sumN)` and `let o = solveNormal(...)`).
 - rigidcollide: private boxUnion/boxEnclose (mathx.cone) used in bvh.cone's build (triBounds, the node bound loops, the bin loops) and in meshTrianglesIn/heightTrianglesIn: Aabb3.union/enclose go through Vec3.min/max = IEEE min/max. NOT yet compiled or measured. refitMesh (bvh.cone ~278, 283) still uses .union/.enclose: change too if the build shows gain.

## NEXT
1. `$env:WT='C:\src\cone-wt-5990'`; run cyc5.ps1 once (build + time) for: pyramid heap ray rayb meshbuild meshray mbox (rounds 9), against base and leaf4 (needs base-pb.exe first). That settles whether minmax, the split, and boxUnion each help. Fix compile errors first (a cheap way: `run.ps1 rigiddynamics build` or congo test of the package).
2. Item 2 ideas still open if the split alone does not reach 1.5x rapier at equal settings: per substep the rows are refreshed (32 gathers per batch, refreshRows) and velocities gathered/scattered 5 times (warm, 2 sweeps, 2 relax sweeps; 12 gathers + 12 scatters each, no shuffle op exists so no transpose); a batch of 1-2 live lanes could run scalar. Arithmetic order must stay (batchedsolve test: last bit equal to the scalar solver). Equal-settings rows: lane 5836's harness (zz-pkgsweep-1673 rs/ and cone/physbench.cone modes pyramid, heap there use n=12 pyramid, 240 steps).
3. Item 3 ideas if boxUnion is not enough (build 1.93x -> under 1.5x rapier): take the node's bb from the bins (left box = union of bins <= best, right = rightBox) and the children's centroid bounds from per-bin centroid boxes, so the per-node pass over order[k] for bb/cb goes; the rare median fallback computes them directly.
4. Then congo test for rigidcollide, rigiddynamics, buoyancy, clothrope, effectsfx, ragdollrig, terraingen, wheelvehicle, xpbdsoftbody (script run.ps1 <pkg> test --jobs 2, WT set); add a test for the ray tree's depth cap (2000 boxes with geometric spacing on a line, queryRay equals brute force) and a mutant; one VM timed run (bench-vm-run.ps1, 7 rounds, master vs head; template zz-pkgsweep-1678/vm-job.sh + zz-pkgsweep-1673/vm-job.sh; add ray and rayb modes of phybench) and the PR with a before/after table (#2640's table = before); quality-pass.md; result.json with `left` for what is unfinished.

## Judgement calls so far
- minf/maxf/vmin/vmax/boxUnion/boxEnclose are package-private (no new public name). A signed zero and a NaN in the solver's min/max now follow compare-and-select (NaN gives the second argument): outputs differ from #2640's only there.
- MaxTreeDepth = 24 and the 64-entry ray stack; World.rayIds private field (from 5989).
