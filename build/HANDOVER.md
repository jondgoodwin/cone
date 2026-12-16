# Lane 4642 -> 4653 -> successor (row 1557, part D) handover

Worktree C:\src\cone-wt-4642, branch lane4642-uni-d, from origin/lane4629-uni-c (c31e1b17f, #2385 head). Pushed? NO (push at the end).
Compiler: build\x64-release (this branch's compiler, no compiler change). Scratch/tools: C:\src\zz-lane4642-s.
Baseline worktree (= #2385 head, same compiler via one.ps1): C:\src\cone-wt-4653b (remove with `git worktree remove` at the end).
Lane label for loaded-run: use your own lane number.

## Done (head = see `git log`; 3 wip commits on top of c31e1b17f)
- 38 http-chain signatures to &uni (iocore, httpconn, httpclient, h3driver, actorhttp, src only), d3.
- d4: all 54+ `match &mut` blocks tried; 114 converted then loop2.py reverted nearly all (only iocore linux.cone's 2 lines stayed): `git diff c31e1b17f --stat` shows 7 files, +41/-41. The blocks stay &mut because the callee (`h.xBodyDrop(a, ..)` etc., a `self: &mut` method) needs &mut. Lines in reverted-d4.txt (56).
- Dependents check: 22 pkgs in pkgs.txt, `congo check` all exit 0 (d5.log).
- Test callers fixed: iocore tests/completeclose.cone (`closeMade(&uni *to)`), h3driver tests h3endpointretry + listenerbusy (`poll(.., &uni ..)`); doc comment iocore/src/iocore.cone:23 (`lp.poll(forever(), &uni out)`). No pegasus3d (non-build) caller of a changed pub fn uses `&mut` (grep).
- Tests (t1.log, one full `congo test` per package, via test.ps1, run beside other loads):
  - iocore: only completeclose failed (compile, fixed; rerun the whole iocore test again to show on head).
  - httpconn: exit 0. httpclient: uppergen FAILED in full run, PASSES alone on head and base (u-head.log, u-base.log): load.
  - h3driver: blockjoin, h3endpointflood failed in the full run, pass alone on head (h-blockjoin-head.log, h-flood-head2/3.log; flood also ok on base); retry/listenerbusy compile errors fixed, pass (h-*-head2.log); bodypiecesh3 fails on #2385 head too (b-bodypiecesh3-base.log: Error 1034 stages piecegenend.cone:364 `d.feed(piece.view())` inside `match &out`, via cryptohash's Digester.feed(self: &uni)): part C's, not mine; report it.
  - actorhttp: t1.log was still running at handover (nohup, may be killed). bodypieces FAILED the same way as bodypiecesh3 (compile 1034, tests/bodypieces.cone:292): check it fails on base too (`one.ps1 C:/src/cone-wt-4653b actorhttp bodypieces <log> mine`). Read the rest of t1.log after "=== actorhttp" for other FAILED lines; run each alone on head and base.

## Left
1. Finish actorhttp test result (above). Re-run the full test of iocore and h3driver on the final head (after any fix) so the checks table has an unflaky "on head" line; or per-test alone runs for the flaky ones as above.
2. pegasus3d against head: build files in C:\src\pegasus3d use the packages; do `congo check` of browser/accountservice-like packages with CONEC of this branch if a quick way exists (pegasus3d is built from its own checkout against C:\src\cone, see zz-pegasus-check). No &mut callers of the changed pub fns were found by grep.
3. The log for the PR (per brief): every remaining `&mut`, who else holds it, or "one holder, waits on <signature>". Counts of `self: &mut`: iocore loop 92, record 10, external 5, iocore.cone 4; httpconn driver 50, serverconn 30, protos 25, clientconn 20, httpconn 6; httpclient core 66, client 30, h3 21; h3driver h3proto 35, driver 23, h3conn 22, plugin 12; actorhttp serverexchanges 53, h3adapt 31, clientactor 27, bodybuffer 6, responder 1. Reasons (roots, reverted-d3.txt): iocore dueOutcome/swapState (OpCore reached through raw pointer *OpCore: compiler row 6), httpconn coreInput/coreAbort/coreHandleTimeout (Conn from `self.conns.borrowMutAt(i)`, an &mut accessor with no &uni twin), removeValue/dropWaiting/copySink (`&mut c.flushing` / `&mut e.sink`, field of an &mut loan), h3driver pushFilled/takeUpTo/dropInbound (`&mut s.inbound`), actorhttp dropValue(&mut bodying); everything else cascades from these (callee by name+arity). Real second holders: none found; all are "one holder, waits on <accessor/raw-pointer/field-of-loan>". roots.py (line numbers shift between rounds, partial). Write the log as the PR text and as a file in the vault Ruminations if short.
4. Wait for #2385 merge (`gh pr view 2385 --json state`), `git merge origin/master`, rerun `congo check` on the 5 pkgs, push, open the PR (base master, ends with the Claude Code line), commit messages end with the Co-Authored-By line. Don't open before #2385 merges; if the train sends it back, say so.
5. Docs: no manual/compiler doc names these signatures except the iocore.cone header comment (done). grep `doc/` for `lp.poll(` if you want to be sure.
6. result.json in C:\src\zz-lanes\<lane>\ with `checks` rows (check, on, command, log, result).

## Learned
- Worktree files are CRLF; tools keep '\r'. `sed -i` is blocked by a hook: use Edit.
- `glob` with `**` needs recursive=True; the src dirs are flat so use `src/*.cone`.
- The full `congo test` of the http packages takes 30-60 min under load; whole-run failures from timing (uppergen, blockjoin, h3endpointflood) pass alone.
