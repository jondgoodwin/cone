# HANDOVER row 1600 (lane 4770 -> successor)

Brief: C:\Users\jondg\MyDrive\Incubator\Cone\Briefs\row-trait-keeps-borrow.md. Kind report; ends with report + pushed branch, no PR.
Worktree C:\src\cone-wt-4770, branch lane-4770-trait-keeps-borrow, base master 61287980d. Probes C:\src\zz-lane4752\p.
Builds: `pwsh -NoProfile -File C:/src/factory/tools/loaded-run.ps1 -LrBuild -LrLane <N> build\cone-build.bat` from the PowerShell tool.
loaded-run REFUSES ("nested") when called from the Bash tool: use the PowerShell tool. Bash tool blocks sed -i / python writes: use Edit/Write.

## What exists (committed WIP + tests, see git log)
- Cause confirmed (check 1): lifetime.c `lifeSigMeets`, the skip `if (!impl->lifenamed && !req->lifenamed) return 1;`. Now
  skipped only unless `recv && lifeKeepAsked() && lifeKeepsParm(impl)` (impl's receiver is `&mut` holding a borrow, method has a borrowed parm after the receiver, nothing named).
- Mode switch for the trial, env CONE_KEEP: unset = B2 (default), `B1` = every match (is, generic bound, conversion), `off` = master behaviour.
  B2 = `fnSigVrefKeepRefusal(trait, impl)` (fnsig.c, new; handles callable traits `&<fn` via parensName `()` too) called from reference.c (virtual-ref match, returns NoMatch)
  and from fnSigConvRefusal (fnsig.c, message, code new ErrorVtableKeeps = 1671 in error.h + test/codes.toml).
- Probes (logs build/probes-4770-a.log, plus probe.ps1 runs; rerun with `build\probe.ps1 <mode> "f1;f2"` through loaded-run): master accepts p_sinkdirect, p_sinklocalfreed, p_sinkfreed, q_fn, q_uni.
  B2 and B1 both refuse all five with code 1671. q_okcopy accepted, q_generic/p_sinklocalplain/q_fnplain still 1168 under both. B1 additionally emits the unhelpful
  `Error 1013: Type declares keep, but none of what it declares has the signature Sink requires` at `struct Keeper is Sink` (B1 refuses at the `is`, generic message) and q_generic: the `is` 1013 + 1168.
  Message seen for p_sinkdirect (B2): "`Keeper.keep` may keep its parameter `t` in `self`, which holds a borrow, but `Sink.keep` does not say a call may keep it, so `Keeper` cannot be used as `Sink` here: where `t` is not kept, name its lifetime (`t: &'t ...`); otherwise `Sink.keep` must say so, which a trait cannot yet."
  IMPORTANT: B2 refuses q_generic's *call* only by 1168 as before (generic sees Keeper's signature); the brief's accepted test "generic with text left unchanged" is test lifetime_trait_keeps_generic_accepted.
- Tests test/cases/lifetime/lifetime_trait_keeps_{local_freed,direct,closure_between,closure_fn,uni} (reject) and _{copy_accepted,generic_accepted,named_accepted} (run) + cases.toml entries.
  On master (CONE_KEEP=off): 7 of 8 failed (the five reject not produced; the two .out/compile issues since fixed). On head B2: 7 of 8 passed, the 8th (named_accepted .out) just fixed to "3\n9" (cumulative count): RERUN to confirm 8/8:
  `python test/run.py --allow-stale lifetime_trait_keeps_local_freed ...` (names above) via loaded-run in PowerShell, with CONE_KEEP unset; logs build/newtests-4770-{off,B2,B1}.log. B1 run: 2 passed 6 failed (B1 reports 1013 at the `is`, not 1671 where the tests annotate; fine: tests are for B2).
  Named-lifetime check: `count(self: &mut, t: &'t str)` on `Tally` (holds `label: &str`) is accepted under B2 (its test passes), so naming clears it.

## Left to do
1. Rerun the 8 new tests on head (B2) -> 8/8; commit.
2. Measure counts, for B1 (CONE_KEEP=B1) and B2 (default), each against master (CONE_KEEP=off) with the SAME compiler, three areas apart:
   - suite: `python test/run.py --allow-stale` (full) in each mode; diff failures vs off. Classify each: true find / sound code needing `&'t` / unclear.
   - packages: `python ..\tools\congo\congo.py test --jobs $env:PYTHON_CPU_COUNT` in C:\src\cone-wt-4770\packages (set LIB/CONE_DEPS per build-and-baseline.md, CONE_KEEP env set), per mode.
   - pegasus3d (C:\src\pegasus3d? find its path; CLAUDE/brief say 346 `&<mut Trait` uses): build/test with each mode.
   Per refusal: does the body really keep the borrow? Does naming `&'t` clear it (try by editing a scratch copy; count (3))? Count how many needed naming.
3. check 4: `&<fn`/`Uni[fn]`: q_fn refused under both (message "This callable may keep its parameter `s` ..."). Still try `Uni[fn(s:&str)]` form; and note a mutating closure that captures a borrow and takes a borrowed parm but keeps nothing is refused until the closure's parm names a lifetime (check whether a closure literal can name `&'t`; if not, say so).
4. Decide branch: B2 unless B2 leaves a "refused" program accepted that B1 refuses — measured: none, B2 holds. Keep B1 as patch beside the report (B1 = the same code with CONE_KEEP default flipped; for a clean patch hardcode mode in lifeKeepMode, produce `git diff` file). Before pushing, replace the env-var switch with the chosen behaviour only (B2 hardcoded, drop CONE_KEEP/`off`), unless the report keeps it as trial tool: decide, say it in judgement calls.
5. Docs: add rule to doc/manual/mem-lifetimes.html "Implementing a trait" (line ~356), and a line in compiler/c/doc phase notes; `python test/run.py --coverage` for ErrorVtableKeeps (covered by tests).
6. Full suite on head (check 5) with logs; merge origin/master; push branch (`git push -u origin lane-4770-trait-keeps-borrow`), no PR.
7. Report C:\src\zz-lanes\4770\report.md: answer first (cause line lifetime.c ~1476, B1 vs B2 counts), evidence table, unsure, next rows; result.json outcome "report" with checks/left; do quality-pass.md first.
