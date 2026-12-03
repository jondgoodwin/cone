# Lane 1567 HANDOVER (rows 804 B+C), worktree C:\src\cone-wt-1562, branch lane-1562-row804
Head: one WIP commit on top of 0879a99d8 ("Row 804 B+C WIP"): DOES NOT BUILD yet. Compiler copied to build\x64-release (done, fresh).
Edit tool only (hooks block sed -i / > / python writes). Build helper: `pwsh -NoProfile -File C:/src/zz-cone-module-tools/loaded-run.ps1 -LrBuild -LrLane 1562 pwsh -NoProfile -File C:/src/cone-wt-1562/build/pkg1562.ps1 actorhttp build` (also `<pkg> test`); pipe through `grep -A3 "^Error"`; takes ~3 min (waits for gate). Env in build\env1562.ps1.
Ports 1564/1565 branches have NO commits yet (checked 3 Dec); merge locally when they do.

## Done (all in the WIP commit)
- HttpResponder -> HttpHandler renamed in ALL actorhttp/src files (not yet in tests/examples/http3/chatapi/h3driver/docs).
- serverexchanges.cone: Exchange calls (xRespond/xStart/xWrite/xFinish/xDrop/xBodyRead/xBodyTo/xBodyBack/xBodyStop), takeExchange, runHandler, handOut, pumpSink removed; h1 field gone; ExchangeHost trait trimmed. KEPT fillHead, live, pends/drainPends/Pend/answerClosed (now never pushed to = dead code; delete if wanted, also `sink`/`lend`/`waitRead` Strm fields and their use in onBodyData/failWaiters if now unused).
- routedserver.cone: routedExchange, Taker.ForExchange, take, stale, Exchange wrappers, handOut, noHandler removed. h3endpoint.cone: Exchange wrappers + handOut removed.
- server.cone: Exchange + phase consts deleted; old `next` deleted, `nextRequest` renamed `next` (its die message still says "nextRequest needs..."; fix text); `listen` with no routes -> listenRouted(addr, cfg.routes(HttpRoutes.make().queue("", "/"))).
- git rm service.cone serverservice.cone responsesink.cone; requestbody.cone rewritten to just BodyErrorKind/BodyError (RequestBody, helpers, jobs gone: nothing else used them).
- actorhttp.cone: svcHost, servicesMade, makeService, servicesCreated, awaitable/post helpers removed.

## Compile errors left (from the last build; list is longer than what was printed, rerun to see all)
Things the deleted files defined that live code still uses: MOVE them (git show HEAD~1:packages/actorhttp/src/serverservice.cone / service.cone) into a live file (e.g. routedserver.cone / clientactor.cone / actorhttp.cone):
- `limitFailure()`, `overloadedFailure()` (clientactor.cone 624, 2103; manualconn.cone 359)
- `tcpTls(given, http2)`, `listenAttempts`, `listenRetryable(code)` (routedserver.cone 120, 152)
- actorhttp.cone ~1040/1048: `post[CreateClientJob]`, `post[RefJob]` in HttpClient (the old client-through-Service path: look at how HttpClient is made; if the actor client path is the only live one, delete the Service branch (`st.made`, handles etc.), else report).
- server.cone: Server.clone/close/closed/waiting/final use `post[SrvRefJob]`, `SrvCloseJob`, `awaitable[ClosedJob/WaitingJob]`, field `id` (id==0 always now): delete the id branches, keep the `act` branches; `Server.none()`, `isNone` drop `id`; remove the `id` field and its constructor args (Server(0u64,...) in server.cone and routedserver.cone listen answer).
- plus whatever follows (iterate: build, read errors, fix).
Then: unused imports from `import aio use ...` etc. (only if the compiler warns).

## Then
1. Migrate tests/examples/docs for the HttpHandler rename (Edit replace_all per file; Read limit 1 first): actorhttp/examples (bodybench ressinkbench serve streamload/server clientbench), actorhttp/tests (about 45 files listed by `grep -rln HttpResponder packages doc`), chatapi/tests, h3driver/tests, http3/src/connection.cone (check same name). Files of lanes 1564/1565 (answerfirst readersink refused resbody server lazyrec recvsize refusedsend page readerbench arrival): list for the final commit, do not edit.
2. Other Exchange users in tests/examples (grep `Exchange\|nextRequest\|servicesCreated\|RequestBody\b`): chatapi, h3driver, stages, httpclient examples. lazyrec imports servicesCreated (1565's).
3. Doc: actorhttp.cone header text (36-122, 346-415, 440-460, 490-513, 612-650: Exchange/Service/svcHost/servicesCreated mentions), doc/reference/*.html (grep `Exchange|svcHost|Service` HTTP pages), compiler/c/doc if any.
4. Commit B (Exchange out) and C (Service out) as separate commits only if it still builds between; otherwise one commit and say so (the WIP commit mixes both: Exchange and Service are entangled via routedserver helpers).
5. Test per brief (merge 1564/1565 branches locally when they have commits; never push; no test/run.py): congo test actorhttp, h3driver, chatapi, stages, httpclient (+httpconn). Log files build\<pkg>-1567-HHmm.log.

## Public names removed (for the report)
Exchange (type and all methods: respond text start startEvents startEventsWith write sendEvent sendComment finish bodySink body isAnswered, field request), old trait HttpHandler (handle(ex: Exchange)) and HttpRoutes.handle, RequestBody (and .read/.to/.readAll), the Exchange-returning Server.next, `servicesCreated`, the no-router `listen` meaning (now the queue route). Renamed: HttpResponder -> HttpHandler; Server.nextRequest -> Server.next.

## Judgement calls
- Route constructor name `respond` kept; a route with neither queue nor respond 404s.
- Taker enum kept with the single variant ForRequest (smaller edit).
- pends/drainPends etc. left as dead code pending the build.
