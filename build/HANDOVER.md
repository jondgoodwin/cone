# Lane 1573 HANDOVER (row 804 B+C), worktree C:\src\cone-wt-1562, branch lane-1562-row804
Edit tool only (hooks block sed -i / > ); Read a file (limit 1) before Edit. Build: `pwsh -NoProfile -File C:/src/zz-cone-module-tools/loaded-run.ps1 -LrBuild -LrLane 1573 pwsh -NoProfile -File C:/src/cone-wt-1562/build/pkg1562.ps1 <pkg> build|test` (env in build\env1562.ps1), logs build\<pkg>-1573-*.log.

## State
- actorhttp src BUILDS (last build before the doc edits and the 0d2eb0426 merge; src logic unchanged since except comments).
- Merged locally: lane-1574-row804-rename (3f5d7e595), lane-1565-row1175 (0d2eb0426), lane-1564-row1174 (an older head; lane 1575 still working there: merge its newer head when it reports; HANDOVER-1564.md is its handover).
- Done: HttpClient lazy service record removed; helpers moved to routedserver.cone; Server.id removed; rename sweep (HttpResponder->HttpHandler, nextRequest->next) in all remaining files incl. responder.out, responderh3.out, lazyrec (servicesCreated lines dropped, header notes it); tests/tokens.cone+.out deleted (no congo/cases entry exists); Strm's sink/lend/waitRead removed, lend.cone deleted (ChunkSink KEPT: client API: streamTo, BodyStream.to, stream.cone BodyFeed). pends/Pend/drainPends stay (xRespond uses them). xRespond and the act==3 chunk-queue branch of onBodyData were kept (needed).
- actorhttp.cone header comments rewritten for Exchange/Service/servicesCreated (lines 35-48, 85-105, 326-390 etc.).

## Left
1. actorhttp.cone ~590-612 "REQUEST BODIES AS STREAMS" block still describes `ex.body()`, read/readAll/to(sink) (RequestBody is gone): rewrite to what cfg.streamBodies() does now (check tests/answerfirst, readersink; `req.body.all(limit)`). Also grep other src comments: `grep -n "Exchange\|svcHost\|Service" packages/actorhttp/src/*.cone`, and doc\reference\*.html (grep `Exchange|svcHost|nextRequest|HttpResponder|servicesCreated` in HTTP pages) and compiler\c\doc: not started.
2. Rebuild actorhttp after merging, then `congo test` actorhttp, h3driver, chatapi, stages, httpclient, httpconn. Classify each failure: rename / port / src. h3driver refusedsend failed once in 3 on 1571's branch (refusal not seen): re-run alone and report, don't fix. Behaviour failures in port tests go to design chat with test name and line.
3. Commit; report.

## Public names removed (for the report)
Exchange (type and methods), old trait HttpHandler(handle(ex)) and HttpRoutes.handle, RequestBody, Exchange-returning Server.next, servicesCreated, no-router `listen` meaning (now queue route), tokenOf/byToken/tokCell (and the tokens test). Renamed: HttpResponder->HttpHandler, Server.nextRequest->next.

## Judgement calls
Server.closed()/waiting() on a none server answer true/0; route constructor `respond` kept; Taker has the single variant ForRequest.
