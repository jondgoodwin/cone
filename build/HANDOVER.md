# Row 861 handover (lane 3091 -> successor)
Lane 1322's earlier note is in git history (`git show 5ed7d014b:build/HANDOVER.md` if it was tracked; else its text is in the brief's "Continue from"). Its "Left", "Judgement calls" and "New public names" still apply, except where changed below.

Read: brief (MyDrive\Incubator\Cone\Briefs\row-861.md, Part 2 and "Answered 30 Nov"), protocol, this note.
Worktree C:\src\cone-wt-1322, branch lane-1322-row861. Never push until finished; FULL gate is the session's. Report goes to Ruminations\row-861-build-report-<date>.md.

## Done by 3091
- Merged origin/master. Conflicts: master had its own http3 `refuseStream(s)` (row 1187-ish); kept master's, dropped mine (`why`, `noOutput`). The client-opened request path still refuses the stream after its record is made (mine). Compiler built (`build\cone-build.bat` through loaded-run -LrBuild -LrLane 3091); `build\x64-release` is current for this head.
- Helpers: `build\pk.ps1 <pkg> <tag>` (whole package congo test, log `build\<pkg>-3091-<tag>.log`), `build\one.ps1 <pkg> <tag> <test> [--bless]`. Edit helper `C:\src\zz-lane1322\edit.py <file> <patchfile>` (all-or-nothing, exact whole lines). A shell hook blocks python write-open and in-place sed inside commands, even in heredoc text: use the Write/Edit tools.
- Package results at this head: quic 6/6, http3 12/12, http2 23/23, httpconn 29/29 (h2credit.out blessed, "16 checks passed"; count checked by hand: 1+3+2+2+4+4). h3driver 37 tests: all ok except h3credit (below); h3endpointflood failed once under load (loaded by two gates), ok alone.
- Fixes: http2 tests `exchange` (idle rounds before ending; stream 1 queued now expects 0) and `connlimits` (one 70000-byte piece) adapted to the gate; http2 `held()` adds one 4096 block per queued buffer (the DATA head block) so h2SendBudget really bounds (peak 410935 vs 393216 budget + 2*20480); h3conn `sendBody` hold rule uses new `Strm.bodyGiven` (the first body piece never waits; before, a queued response head counted as "holding something" and handlers ignoring sendData's return panicked in finish: loopback, loss, tinydata fixed).
- NOT yet run: actorhttp, httpclient packages; the suite; the Cone Congo.

## h3driver/tests/h3credit.cone: in progress (no .out; do not bless until the checks are right)
TEMPORARY in the file: "DBG ..." expectUInt lines, and `p.requests = 1usize` in unread() (restore 4). Findings:
1. unread: after the window is used the server holds 4096 per stalled stream (1 stream: 4096; 4 streams: 16384): one smallest block, probably the window's last piece (below frameRoom, or unacked in QUIC). Either find what holds it (q.held, h.queuedAll, pendingOut) and release it, or relax the check to "streams x 4096" and say so in the report.
2. neverReads / noAcks: a client that never releases gets only 64 KiB per stream (http3 bodyWindow): received = 6553600 = 100 x 65536. So "whole == 100" is wrong for release 0: check received == 100 x 65536 instead; in noAcks set `p.release = 1u32` before the last "every response complete" run. Server peak `most` = 389120 <= sendShare (370083) + 40960 and > sendShare/2: those pass; confirm with a mutant that the share, not credit, is what binds.
3. refused: after fillTry the server still gives a 40-byte datagram (not a 4 KiB pool block), so "no datagram while there is no buffer" is false as written: drop that check. The rest of refused() passed.
Then bless, check each line against the source.

## Left (in order)
1. Finish h3credit. Run actorhttp and httpclient packages (+ dependents by import lines; list them) with pk.ps1 (CONE_DEPS and LIB are set there).
2. Suite `python test/run.py --build` (log build\suite-3091-HHmm.log).
3. Mutants: in-order reader (h3conn creditOf returns noBytesBound; http2 sendCredit unbounded) must stall inOrder(20); one on neverReads. Record.
4. Untimed load rows, H3 and H2 apart (files in the earlier note: C:\src\zz-lane1120\h3busyroomy.cone, h3busysrv.cone; temporary routedserver patch for the count; Bug 130's client). Add 200 HTTP/2 connections with large windows that never read the socket (no panic; refusals by site; connections ended). Report the margin (peak slab-rounding overhead per connection) in r6 and the 100-unread run. State plainly: HTTP/2's sum is not kept past about 128 stalled connections, nor across HTTP/2 and HTTP/3 in one pool; propose the follow-up row.
5. Timed rows are owed (h3driver benches vs master, H2 and H3 apart, plus the small-initial-credit download): say so, or a timed:true checkpoint with timed-request.json if a command can be named.
6. Docs (quic.cone EVENTS comment for Reset, h3driver CREDIT AND MEMORY paragraph, http2.cone sendData comment); merge origin/master again, re-run packages, commit with the trailer, push, `gh pr create --base master` (body ends with the Claude Code line; list new public names).
7. result.json in the lane folder named in your prompt.

## Judgement calls added by 3091
- Merge kept master's refuseStream(s): the client role also resets H3_INTERNAL_ERROR (mine said H3_REQUEST_CANCELLED).
- "First body piece never waits" is a flag (bodyGiven), not "something queued".
- http2 `held()` counts a head block per queued buffer.
- h2credit's small-window client uses creditBudget 1024 (floor 2 KiB): streamWindow must be >= 65535.
