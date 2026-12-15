# Row 1540 handover (lane 4536)
Worktree C:/src/cone-wt-4536, branch docs-manual-uni-1540, base 13a78ecc5. Tools in C:/src/zz-1540: conv.py (compile oracle,
equal class), conv2.py (subset-of-errors oracle for non-compiling blocks), prose.py/pre.py/cnt.py (list remaining &amp;mut in
prose / pre / counts), one.py (check one block with substitutions: `python one.py lib-time.html 175 "a=>b"`). Logs: conv.log,
conv2.log, conv3.log. The shell hook blocks `sed -i` and a shell command containing a write-mode open(): use the Edit tool.
Done (committed): conv.py over the whole manual (123 occurrences in blocks that check as before), conv2 strict (32), conv3
(subset oracle, 31 lines, mostly lib-http). Count 888 -> about 700 (cnt.py prints [pre, prose]).

## Known wrong in conv3's lib-http changes (weak oracle: elided blocks); revert these to &amp;mut
- `client.cancel(&uni lp, dropped)` (httpclient Client.cancel is self:&mut, lp:&mut Loop), ~line 1211.
- the `fn pump(c: &uni tls.Session ...)` block and its `c.transmit(&uni buf[..])`, `s.transmit`, `c.read`, `s.read`: tls Session
  transmit/read take `out: &mut Array[u8]` (verifyDone too). Safest: revert the whole block, ~lines 1482-1570.
- `pub fn make(self: &uni)` in the LayerMaker impl, ~line 1345: the trait httpconn.LayerMaker has `make(self: &mut)`; revert.
- Check the rest of the lib-http diff: Client.send/poll/abortAll/fetchWhole/get and Driver.listenWith/connectAddr are &uni (fine);
  Driver.connect/complete/request/cancel still take `&mut lp` (keep &mut); `sendPieces(drv, s)` params: check what it calls.

## Still to do
1. library.html by package signature (verified in packages/*/src): to &uni: stdinput readLine/readBytes, shuffle and the
   `&mut Rng` prose (~703; Rng methods are self:&uni), tarfile pull/addAll (~1108 `pull(&mut buf, max)`, block 1122-1143:
   `addAll(&mut w)`, `tar.pull(&mut out)`), syntheticMatrix rng, Parakeet.open/transcribe device, voicechat.run device.
   KEEP &mut: osFill, encodeWith out, deflate/brotli/archivestage pull, Engine.open/feed device, TokenSampler.sample rng.
2. lib-time.html:196 `run(&mut synth, 60)` -> `&uni synth` (run's param is &uni; one.py lib-time.html 175 "run(&mut synth=>run(&uni synth" compiles).
3. Remaining marked/not-code blocks: mem-arenas 139-188, mem-regions 429-434, rec-generators 123-130/495, mod-functions 414-426,
   mod-subtyping 415-421, safe-types, others (pre.py lists them). Own-function params that mean unique -> &uni; keep where the
   block shows sharing or an Error text that depends on &mut.
4. Semantic pages (mem-shape, mem-borrowing, mem-permissions, mem-lifetimes, conc-sharing, conc-locks, conc-parallel,
   mod-substitution trait receivers) describe `&mut` itself (alias loans, shared mutable, lock deref): kept; only
   compile-verified conversions apply. Say so in the PR table.
5. Prose follows the example/package it describes. The collections package still spells `self: &mut` (217 &mut vs 69 &uni), so
   lib-collections prose stays.
6. Prove: `python tools/sitecheck.py --out build/sc-head.md --manual doc/manual` through
   `loaded-run.ps1 -LrBuild -LrLane 4536`; baseline build/sc-base.md was started 19:47 on master (check if it finished, else rerun
   against a master checkout). Expect no new fails. PR body: table by page (kept/changed + reason), counts before 888 / after.
   Commit message and PR body end with the attribution lines; result.json needs `checks` rows.
