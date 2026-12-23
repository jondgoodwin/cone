# HANDOVER, lane 5821 (successor of 5818 <- 5814), row W566, worktree C:\src\cone-wt-5814, branch lane5814-atmosphere
Read C:\src\zz-lane-checkpoints\lane-5818.md (its Left list still holds, step 1 is now DONE) and row-W566-design.md.
## Done by 5821
- PROVE FIRST done: tests/atmosphere.cone with the module moved away fails: "Error 1019: The name Atmosphere does not refer to a declared name" (4 errors, "could not compile atmosphere").
  Log: C:\src\cone-wt-5814\build\atmosphere-before-5821.log (copy C:\src\zz-lane-checkpoints\atmosphere-before-5821.log). src/atmosphere.cone is restored and committed.
- Wrote examples/skybench.cone + skybench.slang (compute passes preethamMain / atmosphereMain / sceneMain into an rgba8 storage image; timing of 1920x1080 and 1440x1600
  with a timestamp pair per measurement, tables timed apart, step-0 verdict printed; `--shot PREFIX` writes the 5 sky pairs and 2 hill pairs, 1280x720 BMP). NOT compiled.
  skybench.cone has empty `// spirv-begin skybench.spv SKYBENCH_SPIRV` / `// spirv-end` markers: `python tools/shaders/shaders.py` (through loaded-run) compiles and fills them.
  Unverified in it: libc.sqrtf / atan2f, `tan(radians(35.))`, `let t = if .. { &hd } else { &eye }`, `Array`-less `&list[0usize] as *u8`, `{ ... }` block statement, `print <- if ok {..} else {..}`.
## Next
1. Compile atmosphere.cone: `cd packages/render; . ..\..\build\env.ps1; pwsh -NoProfile -File C:\src\factory\tools\loaded-run.ps1 -LrLane <N> -LrCores 2 python ..\..\tools\congo\congo.py test atmosphere`
   (run it with run_in_background and timeout 3600000: the turnstile queue took ~25 min today and a background run is stopped at the timeout you give). Fix errors (lane-5818 lists doubts).
2. Make the test pass on the GPU, write tests/atmosphere.out, rerun shaders.py after any .slang change.
3. Build and run skybench (`congo run packages/render/examples/skybench.cone`, `-- --shot C:/src/sky-shots/shot`), report numbers; stop-rule >3x Preetham or >1 ms at 1440x1600.
4. Acceptance 4-6 (lane-5818 step 4), result.json, quality-pass, PR.
## Notes
- Python/sed in-place writes are blocked by a hook: use Edit/Write. Loaded-run queue is long (10+ waiting); batch compile fixes to save rounds.
