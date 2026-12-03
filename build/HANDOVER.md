# Handover (lane 1577 tested row 804), worktree C:\src\cone-wt-1562, branch lane-1562-row804
Edit tool only. Build/test: `loaded-run.ps1 -LrBuild -LrLane N pwsh -NoProfile -File build\pkg1562.ps1 <pkg> build|test` (env in build\env1562.ps1). Logs build\<pkg>-1577-test.log.

## State
Merged locally (never pushed): lane-1574-row804-rename, lane-1565-row1175, lane-1564-row1174 (final 53b6381bd), lane-1578-row804-docs (eda6b3fc3).
Test results (head after the docs merge, one comment edit later): actorhttp 70/73, h3driver 35/35, chatapi 6/6, stages 40/40, httpclient 20/20, httpconn 28/28.
actorhttp failures:
- answerfirst: KNOWN, row 1181 (clear/failWaiters drop unread pieces, read answers Cancelled). Both the "Connection: close" scenario and the last (peer leaves mid-body) show it. Not touched.
- bodypieces: "stopped after one piece" prints `200 '...' NOT WHOLE` and `next on the connection: 0` where the .out has 413. A port-test behaviour change, not fixed (see report).
- lazyrec: fixed, .out now 9 checks (six servicesCreated checks removed with the Service); passes alone.
Docs lane 1578 owns actorhttp.cone's "REQUEST BODIES AS STREAMS" comment; its cites (tests/reqbody.cone etc.) exist.
server.Request (pub struct) is used by nothing in actorhttp now; comment reworded, type kept.

## Public names removed / renamed
Removed: Exchange (type and methods), old trait HttpHandler(handle(ex)) and HttpRoutes.handle, RequestBody, Exchange-returning Server.next, servicesCreated, no-router `listen` meaning (now queue route), tokenOf/byToken/tokCell (and tests/tokens), Strm sink/lend/waitRead (lend.cone), HttpClient lazy service record, Server.id.
Renamed: HttpResponder->HttpHandler, Server.nextRequest->next.
Kept: ChunkSink, xRespond, pends.
