# Lane 5877 -> 5878 -> 5885 -> next (row 1694 part 4b) - HANDOVER

Worktree C:\src\cone-wt-5877, branch lane-5877-hpack-decodewith, based on origin/master d284a43bf. Run tests (background, poll under 4 min; run ONE package per pkgall.ps1 call chain is fine, but `runmany.ps1` stops after its first item, so use pkgall.ps1 for `congo test` of packages and runtest.ps1 for one test):
`pwsh -NoProfile -File C:\src\factory\tools\loaded-run.ps1 -LrLane <N> -LrCores 2 pwsh -NoProfile -File C:\src\zz-lane5885-probe\pkgall.ps1 http2`  (logs of lane 5885: C:\src\zz-lane5885-probe\run*.log). Two packages in one pkgall call: only the first ran; use a foreach in `pwsh -Command` (see run14.log's command) or separate calls.

## Done (committed; the last commit adds the http2.cone docs)
- hpack.cone: `HpackDecoder.decodeWith[C, F: fn(ctx: &uni C, name: &Array[u8], value: &Array[u8], sensitive: bool)](self: &uni, block, ctx: &uni C, visit: &F) Result[usize, HpackError]`; `decode` wraps it. DEVIATION FROM THE BRIEF (say so in the PR): the brief's `visit: &uni F` is refused by the lifetime check (Error 1168: a callable bound `F: fn(..)` "may keep what it is handed", mem-lifetimes.html ~line 622), and `&mut F` is refused the same way; only a shared `&F` that changes nothing it captures passes, with the state carried in a context argument `ctx: &uni C` (C holds no borrow so it cannot keep a view). Probe in scratch showed `&uni C` and `&mut C` both pass. New public name: `decodeWith` only. Ask design chat to confirm the signature.
- tests: http2/tests/decodewith.cone (+ .out, 24 checks; failed on master: build/proof-master-5877.log, Error 1024), sse/tests/lineends.cone (+ .out, 4 checks; behaviour guard, its blank-line ending had a CR+LF bug that is fixed).
- sse.cone: `lineEnd` (8-byte SWAR search for CR/LF) replaces the byte loop in `Reader.feed`. sse `congo test`: 5 tests pass (run13.log).
- connection.cone/semantics.cone (brief item 2): `onHeaders` now reads each decoded field straight into `BlockFields` via `readField` (`BlockRead{f, kind}` ctx, capture-free visitor), `finishBlock` joins cookies, result kept in new member `read` and handed out by `takeRead()` to `readRequest/readResponse/readTrailers(f: BlockFields)`. http2 `congo test`: 25 tests pass, 3 examples built (run12.log).

## In progress / to do, in order
1. Dependents' `congo test`: actorhttp chatapi h3driver http3 httpclient httpconn: run14.log (started by 5885, may be finished: read it; rerun any not shown passed).
2. Commit; `git fetch origin`, merge origin/master, rerun http2 + sse tests. Push.
3. Bench harness C:\src\zz-pkgsweep-5877 (h2bench-head.cone uses the OLD decodeWith signature `&mut visit` closure: it must be updated to the ctx form (closure `fn(c: &uni Sink, n, v, s)` with `struct Sink {sink: usize}`; call `d.decodeWith(block, &uni sink, &visit)`) and compile-checked before the VM run; vm-job.sh and runner1694.py are ready). ONE timed request, quiet:false, in the lane folder timed-request.json: command pwsh, args -NoProfile -File C:/src/factory/tools/bench-vm-run.ps1 -BvLane <N> bash C:/src/zz-pkgsweep-5877/vm-job.sh <master d284a43bf full hash> <head full hash>, cwd C:/src/zz-pkgsweep-5877, maxRunMin 60; outcome checkpoint, timed true. Targets: decode (fluke-hpack blocks) within 2x Rust (Rust 151 ns, master 655), SSE within 1.5x (Rust 688/660 ns per 1000 B, master 1640/1818), connection row <= 1.12x (master 4429 vs 3940 Rust). Brief item 4: recheck 'decode requests, Cone's own blocks' (1064 -> 1101 in #2648). SSE profile (item 3) needs `perf record` on the VM, else say the scan was fixed from reading the loop.
4. PR (new branch/PR, not #2648's): before/after table (medians, spreads, Rust figures), the new name `decodeWith`, the signature deviation, quality-pass, result.json with `left` for what is missed (SSE rest if over 1.5x, etc.).

## Judgement calls so far
- A literal's name from the table is copied into scratch before the table can change.
- The visitor form is the ctx form (above), not `&uni F`.
- `readField` takes `name: &str` (converted with `trust name as &str` in the connection's visitor, as hpack's table does).
- Scratch probe package packages/zzprobe5885 was deleted (not committed).
