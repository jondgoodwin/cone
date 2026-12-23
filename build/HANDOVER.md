# Lane 5984 (row 1716, physics part 1b) HANDOVER, first builder

Worktree C:\src\cone-wt-5984 (branch lane5984-physics-1b, base dd526a674 = master; #2640 is merged). No source change is committed yet.
Base worktree for A/B: C:\src\cone-wt-5984-base (detached master, same phybench). Compiler: copied official dd526a674 into build\x64-release.
Scratch/tools: C:\src\zz-lane5984\ (run.ps1, ph.ps1 = run phybench release; build.ps1 builds the worktree's phybench to head-phy.exe;
buildbase.ps1 the same for the base worktree -> base-phy.exe; ab.ps1 = interleaved base/head min+median; modes.ps1 = min per mode of one exe).
Run every one through: pwsh -NoProfile -File C:/src/factory/tools/loaded-run.ps1 -LrLane <N> -LrCores 2 pwsh -NoProfile -File C:/src/zz-lane5984/<script>.
Local timings are noisy (other lanes): compare MIN over 9+ interleaved rounds, never one run.
packages/rigiddynamics/examples/phybench.cone (copy of zz-pkgsweep-1678's) has my extra ray modes: ray (full castRay), rayb (queryRay only, fresh List),
rayc (queryRay, list reused), rayd (rng+normalize only). Uncommitted; copy kept at C:\src\zz-lane5984\phybench.cone. Add the same modes to the VM harness copy (zz-pkgsweep-1678).

## What the harness found (local, min of 9, ns per 20,000 rays at the 1000-body heap)
ray 31.0 ms | rayb (broad phase alone) 22.5 | rayc (list reused) 21.3 | rayd (rng only) 0.11.
So queryRay is ~70% of a ray (about 1.07 us per ray), the list allocation only ~5%, the narrow phase ~0.45 us per ray. 2.8 candidates per ray (55594 per 20000).
An unrolled scalar slab test in raycast.cone rayBoxEnter changed nothing (ratio 1.004 on rayb): the cost is not the box arithmetic. I reverted it.
Hypotheses still to test (each one commit with its measurement): the tree walk visits too many nodes (split at the midpoint of centres, leaf 4: count nodes visited with a temporary counter,
then try an SAH/binned split or leaf 8 or a front-to-back walk); per-node List push/pop on `stack` with bounds checks (use a fixed Array[u32, 64] stack as raycast.cone's mesh walk does);
`let nd = *nodes[ni]` and `let p = proxies[id]` copy 32 and ~48 bytes (read fields through the borrow, or keep node boxes and leaf boxes in flat SoA lists);
the ids sort by function pointer (sortBy(&byId)): use an inline insertion sort. A perf profile on the VM would settle it (perf annotate of cone-phy ray); the sampler on Windows needs a /MAP, /DYNAMICBASE:NO link and was not set up.
Narrow side: worldRayCast (rigiddynamics/src/query.cone) tests all ~2.8 candidates in id order; testing them nearest-box-first needs entry distances from the broad phase,
which needs a new pub method on SweepAndPrune (a new public name: ask design chat, or put it in `left`).
## Still to do (brief part 1b)
1. Rays to <= ~15 ms per 20,000 rays on the VM scale (Jolt 10.1; #2640 head ~23-27 ms) -- see above.
2. Batched solver (rigiddynamics/src/batch.cone, 636 lines, unread by me): rows contiguous with velocities, no gather; split solveBatch into normal and friction halves; target pyramid and heap at equal settings within 1.5x rapier, default settings faster than #2640. batchedsolve test's last-bit check must hold.
3. Mesh BVH build (rigidcollide/src/bvh.cone) 1.93x -> under 1.5x rapier; mesh ray (1.51x) no slower. Harness: zz-pkgsweep-1673 (physbench modes meshbuild/meshray/mbox/mhull/wray/pyramid/heap).
4. One VM timed run (7 rounds interleaved, master vs head, via bench-vm-run.ps1 as a timed-request.json quiet:false, template: zz-pkgsweep-1678/vm-job.sh+onvm.sh+runner1678.py and zz-pkgsweep-1673; lane 5836's own vm-job is deleted).
   Equal-settings rows ("pyramid, equal settings (1 substep, relax 1)") are in lane 5836's harness, not in 1678/1674 phybench: check zz-pkgsweep-1673/cone/physbench.cone and rs/ for them.
5. congo test for rigidcollide, rigiddynamics + dependents (buoyancy, clothrope, effectsfx, ragdollrig, terraingen, wheelvehicle, xpbdsoftbody); quality-pass; PR with before/after table (#2640's table is the "before").
Design doc (code.md step 4/5) not yet written; the brief gives the design, so write only what it leaves out. Checkpoint: C:\src\zz-lane-checkpoints\lane-5984.md.
