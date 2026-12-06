# Row 861 handover (lane 3098 -> successor)
Brief: MyDrive\Incubator\Cone\Briefs\row-861.md (Part 2, "Answered 30 Nov"). Worktree C:\src\cone-wt-1322, branch
lane-1322-row861. Not pushed. FULL gate is the session's. Earlier notes: `git log -p -- build/HANDOVER.md`.

## Done
- Merged to origin/master de4c79725; compiler built; packages green (quic 6/6, http3 12/12, http2 23/23, httpconn
  29/29, actorhttp 75/75, httpclient 21/21, h3driver 37); suite 3071 runs, 3 load timeouts, all 3 pass alone
  (build\suite-3093-e.log, suite-three-3093-f.log). Mutants done (3).
- Docs already written in the package headers (quic, h3driver, http2, http3, httpconn).
- Load rows done (this lane). The "nothing answered" mystery was Git Bash rewriting /hello and /big to Windows paths:
  harness only. 3093's HTTP/2 rows never tested HTTP/2 (probe server had no offerHttp2()).

## Load rows (logs C:\src\zz-lanes\3098\; run beside gate-train at BelowNormal; temporary probe patches reverted)
HTTP/3 (patch: maxHandshaking/perAddress 1100, admitRate 0):
- r6 51x4: 204/204 responded, 0 closed, refused 0, peak heldBytes 25.0 MB, lent 1.3 MB. The extra probe connection
  (52nd) timed out in handshake: expected, count 51.
- 1x100: 100/100 responded, refused 0, held 1.38 MB, lent 0.64 MB.
- 200x100, 64 MiB pool, endpoint count forced to 256 (w200x100, w200x100b): FAILS: 200 of 200 connections closed,
  all 20000 requests failed, refused 0. Cause (by reading, not counted): block budget share/256 = ~196 KB is under
  what 100 streams need; documented in h3driver THE BLOCK BUDGET ("raise the pool, not maxConnections"). On master
  the endpoint count did not reach the budgets (two counts), so master would not end them this way (not run).
  REPORT to design chat: a user raising only H3EndpointConfig's count now gets this (nothing public sets it in a
  routed server today: routedserver uses H3EndpointConfig.make()).
- 200x100, pool 320 MiB (count 256 by default), twice: 20000/20000 responded, 0 closed, refused 0, peak held
  107/93 MB, lent 76 MB. Server private 5.5 GB (the 20000 unread 256 KiB bodies on the heap, as designed); the new
  probe client got only 3 and 1 of 10 requests done in 20 s (slow under that; not investigated).
HTTP/2 (probe with offerHttp2(), 64 MiB):
- 51x4: 51 alive, refused 0. 1x100: alive, refused 0. 200x100: 200 alive, refused 0; second run 183 answered a ping
  within the client's 5 s, 17 did not (no GOAWAY, no RST; refused 0; likely slowness, new client hello took 13 s).
- h2big 200x100 (huge windows, socket unread): no panic, server runs, new clients answered; 114, 114, 90 of 200
  connections ended; refused 6081, 8210, 7272. By site (third run): serverexchanges.cone:989 (drainPends, resets
  that stream) 7245, writer.cone:674 24, stream.cone:45 2, aio.cone:1242 1 (file names only: which package's was
  not checked; the last two groups can end a connection). Why most of the ended connections ended: not looked at.
- Slab-rounding margin per connection: NOT measured (pool totals only: held vs lent above).

## Left
1. Timed round: C:\src\zz-lanes\3098\timed-request.json (python run.py 5 in C:\src\zz-lanes\3098\bench; base =
   master de4c79725, fix = this head; bulkbench-small = quic streamWindow 16 KiB in both). dlbench gives h1/h2/h3
   apart. Report medians, h2 and h3 separately. One unquiet smoke round: no regression seen.
2. Before PR: keep a copy of this note outside the repo, then `git checkout origin/master -- build/HANDOVER.md` (or
   git rm if master has none): lane notes don't merge (164130df5).
3. Report to MyDrive\Incubator\Cone\Ruminations\row-861-build-report-<date>.md (all the above; HTTP/2's sum is not
   kept past about 128 stalled connections, nor across H2 and H3 in one pool; propose follow-up row: an HTTP/2 count
   or one send share across connections and protocols).
4. Merge origin/master, re-run touched packages (build\pk.ps1 <pkg> <tag>), commit, push, gh pr create (list new
   public names from `git diff origin/master...HEAD`; trailer and Claude Code line), result.json.

## Judgement calls
- 3091's and 3093's (older notes): in-order tests fill the newest response first; unread-hold check is a block a
  stream (<= streams x 4096); datagram-retry path untested in h3credit.
- 3098: "200x100 with the count raised" read as raised by a bigger pool; load rows run with -LrBuild beside a gate.
