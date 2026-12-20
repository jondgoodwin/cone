# Row 1615 handover (lane 4939), worktree C:\src\cone-wt-4939, branch lane4939-uni-streams (base ab4df0918)

DONE
- Converted six packages with the probe (C:\src\zz-lanes\4939\probe.py, mode binds) plus manual fixes of multi-line signatures (the probe only matched lines holding `fn`).
- count-mut-fns before 221 (zstd 69 streams 51 deflate 50 brotli 32 iobuf 17 zipfile 2), after 13 (zstd 0 streams 3 deflate 2 brotli 0 iobuf 8 zipfile 0). Re-run to confirm.
- `congo test --no-run` over all 195 packages: 1747 tests + 285 examples built (log C:\src\zz-lanes\4939\norun4.log; no src change since).
- congo test of the six: all pass (brotli after restoring tests/data/own/inflate.cone: brotli-test2.log 6/6; others in *-test.log in the lane folder).
- test/run.py full: 3233 pass, 2 FAIL (suite.log): concurrency_streams_bytecursor and _reader_view passed `&mut Reader` to now-&uni Reader methods. Edited both tests to `&uni Reader` / `(&uni r)` (committed).

LEFT
1. Re-run `python test/run.py concurrency` through loaded-run -LrLane 4939 (the selector `concurrency_streams` matches nothing; my last attempts were refused "nested 3 deep", probably a stale loaded-run ancestry in my shell; a fresh agent should be fine). Confirm both tests pass with their ErrorShapeReshape expectations intact. If the reshape error no longer shows with &uni, look again; keep what the test is about.
2. Run test_congo.py (brief: tests of dependents).
3. List every added ` as &uni` line in the PR text: `git diff origin/master HEAD -- 'packages/*.cone' | grep -E '^\+' | grep -E ' as &uni'` (I added none; one `&uni *(raw ptr)` in iobuf/tests/home.cone was reverted to &mut).
4. Log of lines left `&mut` (13 fn lines; use `python -I C:\src\zz-probe-uni\count-mut-fns.py --list <wt> zstd streams deflate brotli iobuf zipfile`):
   - streams Reader.copyOut/take, Writer.drainTo, iobuf copyOut/take, deflate wideMatch/overlapMatch: `dest/room: &mut Array[u8]`. Arguments are slices from `spare()`/`whole()` (return `&mut Array[u8]` through mem.sliceFromPartsMut; core has no uni slice constructor), and `&uni x[a ..< b]` of a borrowed slice is refused (Error 1034). One holder, waits on that signature.
   - iobuf IoBuf.setLen, .append; IoChain.push, .popFront, .advance (and private grow, called by push): callers in iocore/record.cone (bufGrow, batchPut, ~401/415), http2/connection.cone (309, 381) and http3/tests/loopback.cone:175 reach them through `&mut` receivers/fields (Error 1034 "reached through a mut reference"). shared: reached from the network packages' `&mut` owners (row 1599's ground).
5. Merge origin/master (now cb6c5d597), push, open the PR, write result.json (outcome pr) with the checks table (commands and logs above) and `left`.

Notes: sed -i and python write-mode open are blocked by a hook; use the Edit tool. The fixture brotli/tests/data/own/inflate.cone must stay byte-identical to master (its streams are goldens).
