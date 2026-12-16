# Lane 4642 (row 1557, part D) handover

Branch lane4642-uni-d from origin/lane4629-uni-c (c31e1b17f). Head 836743b38 = wip commit: 38 http-chain fns to &uni
(iocore, httpconn, httpclient, h3driver, actorhttp, src only; `congo check` exit 0 for those 5, d3-r22.log).
Compiler built in build\x64-release (this branch's compiler). Scratch/tools: C:\src\zz-lane4642-s
(uniloop.py = signature loop with callee-arity revert; conv.py + loop2.py = `match &mut` blocks; targets.py; check.ps1; deps.py).
Logs: d3.out, d3-rN.log, reverted-d3.txt (line-level: fn, error, blamed callee), fallback-d2.patch (older, 39 fns).

## Learned
- Worktree files are CRLF; the tools keep '\r'. Git compare must rstrip('\r').
- 252 sig lines tried in src of 5 packages; 38 kept. 14 direct blockers (reverted-d3.txt lines without "callee"): leaf helpers
  that take `&mut` of a value the caller only has as `&mut`: iocore dueOutcome/swapState (OpCore reached through raw pointer *OpCore:
  compiler row 6), httpconn coreInput/coreAbort/coreHandleTimeout (Conn from `self.conns.borrowMutAt(i)`, an `&mut` accessor with no
  &uni twin in iocore/httpconn pools), removeValue/dropWaiting/copySink (`&mut c.flushing`, `&mut e.sink` field of an `&mut` loan),
  h3driver pushFilled/takeUpTo/dropInbound (`&mut s.inbound`), actorhttp dropValue(&mut bodying). 138+57+5 more fell as cascade
  (the callee, by name+arity of the failing call). Layer trait already mostly &uni; only callDone/callAnswered stay &mut.
- Error 1013 at h3driver plugin.cone:129 (Uni[Plugin] as Http3) appeared in d2 when trait/impl differed: fix by hand if trait methods convert.
- A d4 attempt (conv.py on all match &mut + loop2.py d4) gave 114 converted lines, round 1: 35 errors, 6 reverted; I discarded it
  (git checkout) to hand over. Rerun: from zz-lane4642-s: `python conv.py <globs of 5 pkgs src>` then `python loop2.py d4 iocore httpconn httpclient h3driver actorhttp` (~2-3 min a round).

## Left
1. d4 (match &mut) then commit.
2. Tests/examples dirs not in targets (`targets.py tests`): impl fakes (actorhttp tests h3owed, h3endpointfake...) must match traits that converted; run `congo check`-equivalent + `congo test` per touched package.
3. Dependents check: aio archivestage chatapi gpuwork http1 httpdecode netmsg pools process quic stageio stages tls http2 http3 sse http (pkgs.txt), and pegasus3d against head; fix or revert callers.
4. Tests on head for touched packages (check.ps1 -> test.ps1, with LIB incl openssl, ngtcp2, SDL3); a failing test run alone on head and master.
5. The log for the PR: every remaining `&mut`, who else holds it or "one holder, waits on <sig>" (build from reverted-d3.txt + grep of remaining `: &mut`; group by the 14 roots above; real second holders: none found so far — all are one-holder-waits-on-accessor/raw-pointer).
6. Wait for #2385 merge, merge master, then PR so the diff is part D only. Manual/compiler docs naming changed signatures if any.
