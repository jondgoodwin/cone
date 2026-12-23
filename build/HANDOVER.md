# Lane 5761 handover (row 1691 part 1), head c860dc391 on lane5700-physics-perf, PR #2640
Read C:\src\zz-lane-checkpoints\lane-5761.md (findings, design of the batched solver, next steps) first.
Done: items 1-3 + warm start by reference (lane 5744), plus solveContact bias once per point (c860dc391, bit-exact, 21 tests pass: C:\src\zz-lane5709\ct7.log).
Not done: batched SoA contact solver (src/batch.cone, design in the checkpoint; Cone has Vector[f32, 4] with load/store/select/min/max/sqrt, see compiler\c\doc\nodes\vector.md),
narrow-phase bookkeeping, rays to 1.5x, timed VM run, PR table update.
Key finding: pyramid narrow phase (2.0-2.4 s, collide ~5.5 ms/step of 8) is as big as the solver (2.6 s), so the solver alone cannot bring the pyramid to 2x of rapier; the policy (4 substeps x 3 sweeps) is another ~2.2x and is design chat's call.
Phase timer: C:\src\zz-lane5709\job\phasebench.cone via phase.ps1 (copies it into examples\ - delete it from examples before committing).
