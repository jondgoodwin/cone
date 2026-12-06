# UPDATE lane 3019 -> next (read build/HANDOVER.md first; its items 1, 2 and 3 are now DONE)
Worktree C:/src/cone-wt-3014, branch lane-3014-row1093, not pushed, no PR yet. Env: `. build\env.ps1`.
- DONE+committed: server trailers compile (serverexchanges.cone: swap `s.pieces` out first; set `r.trailers` before `r.walk`).
- DONE: CLIENT trailers: `BodyStream.bodyWithTrailers(self) PieceGenWithEnd[HttpHeaders]` (stream.cone `endingTrailers`, `trailStep`, `trailersOf`;
  BodyHolder gained `watchTrailers(fetch, cell) bool`, implemented in ClientConnActor and ClientQuicActor via shared `ex.watchTrailers`; SBody.cell
  (bodybuffer.cone) filled at endBody, or at watch if already over). A failed/cut body ends in its Err, never the end value. BodyStream got private
  fields holder, fetch. Mutant MUT_CLIENT_CUT_WHOLE (stream.cone trailStep). Stale comment at actorhttp.cone ~286 "no call to read them yet" still to fix.
- DONE: tests actorhttp/tests/trailers.cone/.out (h1 chunked + h2 over TLS; call, gzip through transformedEnding both sides, bare, broken) and
  h3driver/tests/trailersh3.cone/.out; both pass; MUT_TRAILERS_DROPPED and MUT_CLIENT_CUT_WHOLE each make both fail (checked). Outputs hand-checked.
  Mutant flag: `congo test trailers --no-cache -D=MUT_X`. `--bless` does not overwrite an existing failing .out: edit it.
- IN FLIGHT: a hidden background pwsh (started by 3019) runs build/runpkgs-3019.ps1: full `congo test` for actorhttp,h3driver,httpclient,stages,actors,stageio,httpconn
  in that order -> logs build/pkg-<p>-3019-full.log (a log exists only once that package starts; each waits for timing windows). Check they finished
  (tail the logs); if dead, re-run the missing ones. Read failing test names from the logs; check any failure on master (C:\src\cone) before calling it load.
- LEFT: (a) fix comments about the old digest Future / "can't send trailers" / "no call to read them yet" (actorhttp.cone 265,286,531; stages.cone 93;
  piecegen.cone header 25-33; genedge.cone 6,364; stageio.cone; pipesource.cone); manual: doc/reference conc-streams.html (digested Future -> end value),
  http pages on trailers (streamWithTrailers, bodyWithTrailers); generator page already has genends.
  (b) item 5 answer for the PR body (yield each vs else sources) and plain-generator cost numbers (IR check or per-element timing).
  (c) language suite `python test/run.py --build` (44 concurrency compile timeouts at baseline in build/suite-3014-0000.log: re-run those alone with
  --compile-timeout 120 and on master; name them), test_congo.py, Cone Congo build + test_congo with CONGO_EXE.
  (d) git fetch + merge origin/master (base 131e03ad1), rebuild if the compiler changed.
  (e) push; Linux: `bash /c/src/zz-cone-module-tools/linuxq.sh "<full hash>|actors stages actorhttp h3driver httpclient|suite"`.
  (f) open PR (do not merge); report: reach = everything (compiler change); judgement calls below.
- Judgement calls added: client method `bodyWithTrailers`; `watchTrailers` returns bool (a void behaviour cannot be awaited); TrailerCell reused client side;
  a trailer-less body ends with an empty HttpHeaders; tests print only "an Err" for a failed body (how much came before an h2/h3 reset is timing).
- Tools: hook blocks in-place sed/python writes (even the text in a heredoc); edit with the Edit/Write tools or pwsh scripts (C:/src/zz-lane3019-*.ps1, CRLF-aware).
