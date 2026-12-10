# HANDOVER, lane 3714 (successor of 3699), row 1091. Worktree C:\src\cone-wt-3699, branch lane-3699-row1091.

DONE and committed (see git log): src changes in packages/actorhttp: 503 (not 408) at the deadline; HTTP/1.1 keeps the connection
when the body was read (`whole = !r.streamed || r.bodyEnd` in expire); Server.lateAnswers() (ServerActor.lateAnswerCount, answerLate/askLate,
counted in xAnswer's !ok branch: counts EVERY answer that finds its request gone: deadline, reset, 413); actorhttp.deadlinesArmed()
(armedDeadlines atomic, bumped where rec.dueAt is set); three mutants in serverexchanges.cone: MUT_NO_DEADLINE_CANCEL (failWaiters skips
g.cancel()), MUT_LATE_ANSWER_KEPT (xAnswer !ok doesn't drop), MUT_ANSWER_BY_SLOT (xAnswer ok ignores rid); docs in actorhttp.cone header/server.cone.
tests/requestlimit.cone/.out updated 408->503 (slow case now `until "took too long"`, "connection closed" line dropped; NOT RE-RUN since).
tests/requestdeadline.cone + .out (new): passed (all "yes") before the last small edits (debug prints removed, settle loop between h2 waves
added, the "five/good" line removed from .out) -> RE-RUN once:
`pwsh -NoProfile -File C:\src\zz-cone-module-tools\loaded-run.ps1 -LrBuild -LrLane <N> pwsh -NoProfile -File build\t.ps1 requestdeadline`
(build\t.ps1 <test> [MUT_X] runs congo test with the env set; build\tb.ps1 blesses). Check the .out lines are all ": yes".

FINDINGS
- MUT_NO_DEADLINE_CANCEL and MUT_LATE_ANSWER_KEPT make requestdeadline FAIL (good).
- MUT_ANSWER_BY_SLOT did NOT fail it: h1's stream id is always 0, and B (pipelined after A's 503) is handed at ~1.0 s while A's handler answers
  at ~1.4 s (took 1802 ms confirms B handed during A's handler), lateCount==1 after; yet with the mutant B still got "own". Not understood.
  A rerun of the mutant (A late 400 ms, B /own 800 ms) did not finish in 10 min: it was waiting on a timing window of lane 3295 (timing.flag,
  expires ~10:43), so unknown whether it hangs. Next: run it again; if B still gets "own", find why (state of streams[0] when A's answer comes),
  or hit the slot differently (h2/h3 stream ids never reuse, so only h1 can). The brief's third mutant cannot be caught by an h2 100-stream test
  alone: say so in the report if you cannot make h1 do it.
- h2 100-stream part was flaky once under load (109 five / 91 good): a cap on live handlers while the first wave's late handlers still run; fixed
  by waiting for lateCount>=50*wave between waves; late /n handlers answer at once (only /never waits 400 ms, for the h1 slot case).
- aio.sleep(d) has IoLimits.none(): it does NOT wake on the request's group; a handler must use aio.sleepIn(d, IoLimits.within(req.group)).
  That is the brief's "not verified: whether every handler-side await wakes on the cancel group": say so (test /back).
- Back end stand-in: a 30 s sleepIn with the request's group (row 803's HttpClient not used). Say so.
- A timing window of lane 3295 made every loaded-run -LrBuild wait.

LEFT: re-run requestdeadline + requestlimit + whole actorhttp congo test (Windows); mutant BY_SLOT; h3driver case (pattern tests/answerfirsth3.cone:
add a 503-at-deadline + late-answer-dropped case, one is enough as the exchange code is shared) and run h3driver, httpconn packages; merge
origin/master; Linux through linuxq (commit+push first) for actorhttp, h3driver, httpconn; timed row: latbench uses h3driver's own server so has no
route deadline; use packages/h3driver/examples/latreq.cone if it serves through actorhttp, else a tiny example with/without requestWithin,
alternated, via timed-request.json (quiet window, maxRunMin<=60). Then PR, report with judgement calls: 503 over merged 408 (row 1340 semantics
change), kept 1340's cut of a response begun at the deadline (brief says leave it; 1340 is ruled) and the test is "streamed ends before the
deadline untouched", lateAnswers counts every answer finding its request gone, no Retry-After; public names for Jon: requestWithin (1340),
Server.lateAnswers(), actorhttp.deadlinesArmed().
Edit files only with Edit/Write (a hook blocks in-place scripted writes). Result file: C:\src\zz-lanes\<N>\result.json.
