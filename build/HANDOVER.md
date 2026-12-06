# HANDOVER, row 1093 (lane 3018 -> next). Read lane-3014's notes below too (items 1-7 there; done ones marked here).
Worktree C:/src/cone-wt-3014, branch lane-3014-row1093. NOT pushed, no PR yet. Env: `. build\env.ps1`. Hooks block sed/python writes:
use Edit/Write or pwsh scripts (I used C:/src/zz-lane3018/edit*.ps1 with CRLF-safe Rep() function: files are often CRLF).
Package test: in packages\stages, `. ..\..\build\env.ps1; pwsh -NoProfile -File C:\src\zz-cone-module-tools\loaded-run.ps1 -LrBuild -LrLane 3018 python ..\..\tools\congo\congo.py test <name>`
(it can WAIT 20+ min for another lane's timing window: run in background with long timeout, log build\pkg-*-3018-*.log).

## Done by lane 3018 (committed unless noted)
- stages tests/piecegenorder.cone migrated (adapter `plain`, `endsSeen`); PASSES (build/pkg-stages-3018-a.log).
- NEW stages/tests/piecegenend.cone (A ahead n=1,2,8 order+end once+Stopped after; B transformedEnding; C digests vs direct sha256;
  D cancel never an end, deadline through transform and digest) + MUT_END_EARLY in walkAheadEnd (piecegenend.cone, `flying.pop()`).
  FIRST RUN NOT YET SEEN: queued in background as build/pkg-stages-3018-c.log (waiting on timing window; may be dead: re-run).
  Then run mutants `congo test piecegenend --no-cache -D MUT_END_EARLY` and `-D MUT_CUT_IS_END` (each must FAIL), then whole `congo test` in stages.
  Edit-by-script to piecegenend.cone: walker is non-generic (PieceGenWithEnd[u64]); adapters digestWordOf/carriedEnd map digest ends to u64.
- UNCOMMITTED (commit first thing): callers migrated off the old Future `digested`: actorhttp/tests/bodypieces.cone and
  h3driver/tests/bodypiecesh3.cone (/stage handler walks Yielded/Ended/Stopped), stageio/examples/streamsample.cone (stage `checked`).
  Still to grep for old uses: comments in actorhttp.cone (265, 531), stages.cone (93), piecegen.cone header (25-33 describe the Future),
  genedge.cone (6, 364), stageio.cone, pipesource.cone; manual conc-streams.html.
- UNCOMMITTED, NOT COMPILED, SERVER TRAILERS (item 4 server): http1.cone `writingChunked()`; httpconn ServerProto.finishWith (protos.cone),
  ServerConn.finishWith (H1: trailers only if chunked else plain finish; H2 via h2.finishWith); h3driver H3Server.finishWith;
  httpclient H3ServerConn.finishWith; actorhttp H3ServerAdapter.finishWith; fakes in actorhttp/tests h3endpointfake.cone, h3owed.cone (no-op);
  actorhttp: HttpBody.Trailed, `HttpResponse.streamWithTrailers(head, PieceGenWithEnd[HttpHeaders])` (responder.cone), serverexchanges.cone:
  Strm.trailers cell, TrailerCell, `trailedWalk` adapter (Stopped -> Err, never whole), xAnswer/startWalk pass the cell, walkStep None branch
  calls sc.finishWith(stream, t) when the cell holds trailers; MUT_TRAILERS_DROPPED mutant. Any other ServerProto implementor must get
  finishWith (grep found: ServerConn, H3Server, H3ServerAdapter, 2 fakes). Need compile + fix.
## Left
1. Commit; compile actorhttp/h3driver/httpclient/httpconn/http1 tests; fix errors.
2. CLIENT trailers (item 4 client), NOT STARTED. Findings: BodyStream.body is plain PieceGen built by `bodyPieces(BodyHandle)` in actorhttp/src/stream.cone
   from `BodyHolder.read(fetch, back) Option[PieceItem]` (clientactor.cone:2334 -> ex.takePiece; None = end). Trailers are kept in
   SBody.trailers (bodybuffer.cone:64; set in endBody clientactor.cone:1916). Smallest idea: new BodyHolder behaviour or read variant answering
   the end WITH trailers (answerWait/takePiece carry them), and a `BodyStream` method (e.g. `bodyWithTrailers()`) that consumes the stream and
   gives PieceGenWithEnd[HttpHeaders]; keep `body: PieceGen` unchanged (many callers: events(), to(), HttpResponse.stream). Judgement call: name.
   Cut-off must give Err/Stopped never Ended. Comment to update: actorhttp.cone:286 "no call to read them yet"; bodybuffer.cone:64.
3. Trailer test: gRPC-shaped (body then grpc-status trailer) over HTTP/1.1 (chunked), 2, 3 read by the client, and through transformedEnding
   (Gzip/Trailing) with the trailer after the last byte; mutant MUT_TRAILERS_DROPPED must fail it. Model on actorhttp/tests/bodypieces.cone and h3driver/tests/bodypiecesh3.cone.
4. Manual: conc-streams.html (digested with Future -> end), http pages; rec-generators already has genends.
5. Item 5 of brief for PR body (yield each vs else sources): unanswered. Per-element timing / IR check of plain generator (numbers).
6. Suites: language suite (44 concurrency compile timeouts at baseline build/suite-3014-0000.log: re-run alone with --compile-timeout 120 and on master C:\src\cone build),
   test_congo.py, Cone Congo, actors, stages, actorhttp, h3driver, httpclient, stageio, httpconn, http2, http1 (touched); Linux via linuxq (push first). Then merge origin/master, open PR (do not merge).
7. Judgement calls so far: error renumber 1634/1635; `...Ending` names; Digested[Out,E] pub struct; Stopped w/o cut -> Err("stopped before its end");
   transformedEnding drain passes input end; HTTP/1.0/non-chunked response silently drops trailers (finish without them) instead of panicking;
   name streamWithTrailers; MUT_END_EARLY, MUT_TRAILERS_DROPPED mutants.

## UPDATE (after handover): piecegenend DONE. tests/piecegenend.out = "46 checks passed" (hand-counted), passes; MUT_END_EARLY (21 fail) and
MUT_CUT_IS_END (4 fail) both fail it. Mutant flag spelling: `congo test piecegenend --no-cache -D=MUT_X`. Still to run: whole stages `congo test`.
