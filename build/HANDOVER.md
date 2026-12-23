# Lane 5989 (row 1716, physics part 1b) HANDOVER, second builder (successor of 5984)

Worktree C:\src\cone-wt-5989, branch lane5989-physics-1b (base dd526a674 = master, #2640 merged). Compiler copied into build\x64-release (official dd526a674).
Read C:\src\cone-wt-5984\build\HANDOVER.md too (harness, how to run). My scratch: C:\src\zz-lane5989\ (copied from 5984's; paths fixed).
Run every script through: pwsh -NoProfile -File C:/src/factory/tools/loaded-run.ps1 -LrLane <N> -LrCores 2 pwsh -NoProfile -File C:/src/zz-lane5989/<script>.ps1
 - cycle.ps1 <rounds> <modes...>: builds head phybench (build.ps1 -> head-phy.exe), then interleaved A/B vs base-phy.exe (master) per mode, min and median.
 - cyc2.ps1 <newname> <oldname>: builds head, saves as <newname>.exe, A/B against <oldname>.exe (leaf4.exe = current head, leaf8.exe = TreeLeaf 8) for comparing two heads directly.
 - Local timings are noisy (other lanes): compare MIN over 9+ rounds; two heads against each other beat two runs against master.

## Done: item 1 (rays), 3 commits on the branch (all local; nothing pushed, no PR yet)
KEY FINDING (from `conec --asm --strip -o <dir> rigidcollide.conebuild`, run in ~/.congo/lone/phybench-*/release): `f32.min`/`f32.max` compile to IEEE minimum/maximum, about TEN instructions each
(cmpunord, and/or, sign handling), not minss/maxss. The ray box test did twelve per box. A compare-and-select (`if a < b {a} else {b}`) is one instruction.
I added private `minf`/`maxf` (inline) at the end of rigidcollide/src/mathx.cone (package-private, no new public name).
 - 7f73e1e83 queryRay: fixed `Array[u32, 64]` stack (build caps depth: MaxTreeDepth 24 then splits by count), `rayBoxHit` inline slab test with minf/maxf, nodes read through the borrow. ray 19.54 -> 12.85 ms local (0.66x), rayb 16.59 -> 11.37.
 - 8c5db46dc leaf entries (`LeafEntry` lo/hi/layer/id, list `leafs`, filled at the end of buildTree) so the leaf loop reads one line, not order[k] then proxies[id]; `sortIds` (insertion sort up to 24, else sortBy) in queryRay and queryBox. rayb 18.15 -> 7.70, ray 19.67 -> 11.00 ms.
 - b01de6aaa World.rayIds (private scratch list) used by worldRayCast so a cast makes no list: no measurable change (11.0-11.6 either way).
Local scale: master ray = 19.2-19.6 ms local, the VM measured ~27 ms for it; target under ~15 ms on the VM => about 10.5 ms local. Head is at 10.0-11.6 local: probably 14-16 ms on the VM, borderline. TreeLeaf 8 gave min 9.56 vs 10.94 (leaf 4) in one A/B but the medians said the opposite: not decided, left at 4. Ideas left for rays if the VM says over: binned SAH split in buildTree (visits were 50 nodes / 4 leaves / 2.8 candidates per ray at midpoint split), testing both children at the parent, TreeLeaf 8. Narrow phase (ray minus rayb) is about 3.3 ms: rayBox in raycast.cone loops with vecGet/vecSet and divides per call.
Also queryBox uses the new leafs and sortIds (not separately timed; the box query is in the mbox/queryBox rows of the VM harness: check it is no slower).

## NEXT (in this order)
1. Item 2: the batched solver, rigiddynamics/src/batch.cone (636 lines; I read lines 1-150 only: header, V3/M3/Vel structs, slot layout `Slots`=109 vectors per batch, `Rows` struct with body table `bt` gathered/scattered per batch).
   FIRST use the min/max finding: batch.cone lines ~522-536 use `V4.max/.min` (vector max may be the same slow IEEE form: check the asm of the batch solve for `maxps` vs cmpunord sequences; if slow, write `vmax(a,b) = select(a>b ...)` or the vector compare+blend the language gives) and contact.cone (scalar solver) lines 300, 321, 324, 421, 424 use `.min`/`.max`: replace with a private minf/maxf in rigiddynamics (e.g. in common.cone, non-pub) -- batchedsolve test's last-bit check must still hold (run `congo test` in rigiddynamics).
   Then the brief's design: keep a colour's rows and velocities contiguous so no gather is needed; split solveBatch into normal and friction halves (#2640: about 430 vector spills per four contacts). Target pyramid and heap at equal settings within 1.5x rapier, default faster than #2640. Equal-settings rows are in lane 5836's harness (zz-pkgsweep-1673/cone/physbench.cone and rs/), not phybench: look there; the pyramid/heap modes of phybench (packages/rigiddynamics/examples/phybench.cone) also exist.
   Other `.min(`/`.max(` sites in both packages (73): manifold.cone 36, raycast.cone 3 (lines 236, 242 rayBox-like slab, 271), joint.cone, world.cone 14, character.cone: replace in hot paths only, measure each.
2. Item 3: mesh BVH build (rigidcollide/src/bvh.cone, 4 min/max sites) 1.93x -> under 1.5x rapier; mesh ray (1.51x) no slower (rayMesh in raycast.cone uses rayBoxEnter, which now has minf/maxf: should already be faster). Harness: zz-pkgsweep-1673 (physbench modes meshbuild/meshray/mbox/mhull/wray/pyramid/heap).
3. One VM timed run (7 rounds interleaved master vs head) via bench-vm-run.ps1 as timed-request.json quiet:false (template: zz-pkgsweep-1678/vm-job.sh+onvm.sh+runner1678.py and zz-pkgsweep-1673). Add the ray modes (ray, rayb) to the VM harness copy of phybench.
4. congo test for rigidcollide, rigiddynamics + dependents (buoyancy, clothrope, effectsfx, ragdollrig, terraingen, wheelvehicle, xpbdsoftbody) through loaded-run -LrCores 2 (script: zz-lane5989\run.ps1 <pkg> test --jobs 2); I have NOT run any congo test yet (the world.cone struct gained a private field `rayIds`, and rigidcollide's tests cover queryRay/queryBox: run them first). A test for the ray tree's depth cap (many near-identical boxes) is not written: add one to rigidcollide tests (e.g. 2000 boxes on a line with geometric spacing, then queryRay result equals brute force), and a mutant.
5. quality-pass.md, design note not written (brief gives the design), PR with before/after table (#2640's table is the "before"), `left` in result.json for whatever is unfinished.

## Judgement calls so far
- minf/maxf are package-private (no new public name). MaxTreeDepth = 24 and the 64-entry stack: a depth cap in buildTree changes the tree for degenerate data only (the same ids come out; sorted ascending).
- World gained a private field rayIds (the only constructor is World.make); no public name.
