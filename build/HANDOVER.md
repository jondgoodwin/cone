# Lane 1453 (row 1042 part 2) HANDOVER 4 (2 Dec)
Worktree C:\src\cone-wt-1442, branch lane-1442-row1042. Scratch C:\src\zz-lane1453 (drives.ps1 = the drive-by-drive tool; raw-*.log; p\t1.cone probe; wt = detached worktree at ffeefc22f with a conec build, remove with `git worktree remove --force C:/src/zz-lane1453/wt` when done). Run the 14: `$n=(gc C:\src\zz-lane1442\names14.txt) -split ' '; pwsh -NoProfile -File C:\src\zz-cone-module-tools\loaded-run.ps1 -LrBuild -LrLane 1453 python test/run.py --allow-stale --timeout 120 --compile-timeout 120 @n`. Build: `loaded-run.ps1 -LrBuild -LrLane 1453 cmd /c C:\src\cone-wt-1442\build\b2.bat` (PowerShell tool).

## Done
- Streams ruling (a) built in reshape.c rcWalk: bit 32 of `ind` = "past a reference or pointer that is not the argument itself"; in inner mode (rcDirectSet) a raw-pointer field of a shapeChanging struct reached with bit 32 clear is walked as that struct's own block (no rcPointsAtDirect test). No other pointer kind excused. 14 of 14 pass (build\fourteen-1453-a.log). Group A diagnostics identical to master's (same Error lines, counts 13/5/4/13/1, no duplicate).
- lentshaping.cone: refused 1339 (master accepts). collection_flow_view_other_name_ok.out blessed: 7 / 7 5 / 7 9, checked by hand against the source.

## The probe gap (reject_gen.cone, drives 0..28), refused drives
- master: 3,4,5,6,7,8,11,16,18,22,23,24,25,26,27,28 (16)
- ffeefc22f: all but 14,15 (27; 28 error lines)
- this build: 0,1,2,3,4,5,6,7,8,11,16,18,21,22..28 (20)
- Open against ffeefc22f (same as master): 9 held_voice (HoldVoice{&mut Voice}), 10 in_list (Cast), 12 in_owner (Uni[Voice]), 13 in_lists (List[List[f32]]), 17 in_app (App{voice: Voice}), 19 in_shared (Rc[mut, Voice]), 20 in_array (Array[Voice]). The test collection_flow_view_other_name_reject (from ffeefc22f) FAILS on exactly these 7 calls (lines 121,126,136,141,151,161,166).
- Why (probe C:\src\zz-lane1453\p\t1.cone): each is a PUSH to the list field C of a Voice reached through a reference to Voice (or a struct/owner/array holding Voice), in a callee. The set {C} only counts a reference at C. "Reaching R is left to the receiver loan" fails: the receiver (Voice) loan asks shapeTypeReshapes(callee, Voice), and siCallType (shapeinfer.c ~918) skips an argument `&mut w.pack` (a List) when cont = Voice, so `pushv(w: &mut Voice){ w.pack.push() }` is "no reshape of Voice" (a store `w.pack = ...` is, so reload/storeh are refused). Direct `w.pack.push()` is refused only by reshapeCallBody's receiver-field block 2.
- Tried: adding R (lent) to the set in pwReachDirectOf: closes 9,12,19,20 (not 10,13,17) but fails 7 of the 14 (collection_reshape_success `log.append(body.view())`, appendImm, flow_args_borrow, ...): the set rule has no receiver/owner/perm exemptions for a reference to another value of type R. Reverted.
- Two ways to close them, both outside the ruling (a semantics change; for design chat): (1) shapeinfer siCallType: an argument that is a borrow of a field (held by value) of a value of type cont, with a callee that reshapes that field, counts as reshaping cont (mirrors reshapeCallBody block 2; more refusals everywhere a Voice loan is held, counts needed); (2) an R-reach in the set with the receiver exemptions (owner/recvowner, ArgHeldAlone, &imm/&uni) ported.

## Still to do
1. Design chat: choose how to close the 7 (or accept them as master's existing gap). Until then collection_flow_view_other_name_reject fails; split the 7 into a _gap file if the gap is accepted.
2. Mutant (restore `others = !followed && ...` in pwReachOwned; reject test must fail) not run: the reject test fails already, so run it once the 7 are settled.
3. Counts (suite vs C:\src\cone-wt-1430\build\base-fail-0300.txt, packages, Cone Congo, pegasus3d; stop at ten), ASan (linuxq, lentshaping prints 5 for 7 on master), merge origin/master, PR (FULL).
Judgement calls: PtrTag-as-by-value in the chain (flowpath); bit 32 = "not the argument itself" (reshape.c); sets limited to 12 structs and 64 dups, overflow = type-only; owner P kept so blocks 1/2 of reshapeCallBody see the direct parent.
