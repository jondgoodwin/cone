# HANDOVER, lane 5356, row 1309 (trust sweep of core)
Worktree C:\src\cone-wt-5356, branch lane5356-trust-core, base fc5abcf05 (official compiler = base; copied to build\x64-release, no build needed).
Scratch: C:\src\zz-lanes\5356 (map0 = baseline full map; core0.txt = core's 348 baseline site lines (23 test-only); core-sites-view.txt; others0.txt = other packages' counts by kind, excluding core; edit1.py/edit2.py scripts; hdr.py).
Baseline counts for core.cone (map0): extern 57, intrinsic 190, ref-from-ptr 77, reinterpret-text 17, deref 6, reinterpret 1 (including test-only ones).
Hooks block `sed -i` and `open(...,'w')` inside Bash commands: write scripts with the Write tool, or use Edit.
loaded-run: use `loaded-run.ps1 ... pwsh -NoProfile -Command '...'` for commands with --out (parameter ambiguity). A full map takes ~25 min including the wait; run it in the background.

## Done (committed WIP, bc873eea6)
- Bulk marks by script: `trust` before mem.readRaw/writeRaw/moveRaw/finalize/atomic*/sliceFromParts*, before `X as &T` casts, `&b[..] as &str`.
- Header `trust` on: Array.mergeBoth/mergeRuns/mergeFromBothEnds/sort4To/insertTail/insertHead/swapAt/ce/partitionBy/partitionEqual/stablePartition, strRead8, Hasher.read4, utf8BadAt, every Atomic.*Ordered.
- Vouched externs (declaration `trust;`): panic, processSeed, textGrow, textFinish, rawBlockAlloc, rawBlockAllocAligned (the last two are my call: they take no pointer; list as judgement call).
- Other calls marked: libc.memchr/strlen, rawBlockResize/Release/ReleaseAligned, floatShortest*/floatDigits*, mainErrorRecord, parseF32/64, `&cone_heapRegion`, `done as TextDone`, median3's `*swaps` (trust { }).
- @needstrust + one-sentence doc promise: cstr.len, cstr.view, TextOut.writeBytes/over/record/setBuffer, RawBlocks.resize (both MEMSTATS halves)/release, MemRegion.resize (both halves)/release.
- Comment fixes: AlignedBlock, uniArrayFromParts.
- `--only core --no-tests` map (C:\src\zz-lanes\5356\map1) compiles. Its only core lines left are 4 needstrust sites: Uni.free [release] ~4487, Rc.free [release] ~4525, TextOut.writeStr [writeBytes] ~6002, Error.reportFailure [record] ~6312. Mark each call with `trust`.

## Left
1. Mark those 4 needstrust calls, plus any the full map shows (sort's `(scratch as &MemRegion).release(...)`, other callers of RawBlocks.release/resize, MemRegion.resize/release in core).
2. Uninstantiated generics (map0/generics.txt: only ~69 distinct core source generics, most iterator adapters with no sites). Read and mark: Array.position (`pred((p + i) as &T)`), Array.asArrays/mutArrays (mem.sliceFromParts* needs trust), mem.arrayHash (`sliceFromParts[T](a as *A as *T, n)`, ~line 4867, inside the mem module so names are unprefixed; also lines ~4900-4925 with writeRaw/moveRaw look unmarked), Array.sortUnstableByKey, selectNthByKey, nbr* generics. debugArray looks clean. Grep the mem module (~4700-5100) for unmarked raw ops.
3. MEMSTATS halves of RawBlocks, MemRegion, the regions (`#if #defined("MEMSTATS")`): check marks; compile core with -D MEMSTATS to type-check (no linking).
4. Full map again (`python tools/trustmap.py --conec build\x64-release\conec.exe --jobs N --out C:\src\zz-lanes\5356\map2`, via loaded-run and pwsh -Command): expect no line for packages/core/src/core.cone. Compare counts by kind with map0 for the PR (others0.txt for the other packages): only new needstrust lines and fewer extern lines elsewhere.
5. doc/design/safety.md: principle 5 (~line 39) and scorecard row "raw pointer deref / arithmetic gated by trust" (~70) say what section 4 says (trust is a keyword whose cover is recorded and reported, not yet refused); add to section 4 the sentence that core is the first package swept (rows 1310-1315 follow).
6. Check a marked inline/generic body stays covered when another package compiles it from core's include file (the full map shows it: no core.cone lines).
7. Acceptance: --llvmir of 3 test programs (sorts; splits and trims text; Atomic) same before (official compiler, base core) and after apart from line numbers; congo test for core, collections, format; compiler suite (python test/run.py). PR lists: each @needstrust fn and its promise, vouched externs, header-trusted fns, step-3 sites, public core fns taking *MemRegion (sort scratch, deserialize r, grep for others), easy rewrites noticed (e.g. median3's raw swaps counter).
8. PR against master; result.json outcome pr with checks and left [].
