# HANDOVER, lane 3696, row 1137 (item 2 of brief Briefs/row-1132.md: HttpResponse.events / eventsWith, heartbeat, relay)
Worktree C:\src\cone-wt-3696, branch lane-3696-row1137, base master 3979fdd5a. Worktree is clean/complete (the machine is
very slow: git ops took many minutes, run long git ops detached with Start-Process, never in a 10-min background task).
Compiler copied into build\x64-release (master == base, packages-only change, no rebuild). Helpers: build\env.ps1 (env vars),
`pwsh -NoProfile -File C:/src/zz-cone-module-tools/loaded-run.ps1 -LrBuild -LrLane 3696 pwsh -NoProfile -File build/t.ps1 <testname>`
runs one actorhttp test via congo (baseline: bodyevents ok). Files must be edited with Edit/Write (a hook blocks python write-open).

## Done (committed WIP, may not compile yet)
serverexchanges.cone: Strm got `beat: Option[Duration]`, `beatAt: Option[Instant]` (constructor at ~line 356 updated);
host struct got `beats: bool` (make() updated). NOTHING ELSE yet.

## To do (design already settled by reading code; items 1,3,4 are already on master: sized, walkStep, MUT_NO_WRITE_TURN)
1. responder.cone: `HttpBody.Streamed {pieces; beat: Option[Duration];}`; fix `stream()` ctor (add None[Duration]) and the match
   `case var &mut Streamed(s)` in serverexchanges.cone ~line 673 (take s.beat too; pass to startWalk).
   Add `HttpResponse.events(events: EventGen)` -> eventsWith(ResponseHead.make(200u16), events, None[Duration]) and
   `eventsWith(head, events: EventGen, heartbeat: Option[Duration])`: checkResponseHead, add Content-Type text/event-stream and
   Cache-Control no-cache unless head.headers.has(..), body Streamed(Some(Uni(eventPieces(events))), heartbeat) (non-positive -> None).
   EventGen is `alias EventGen = Uni[actors.AsyncIterator[Result[sse.Event, AnyError]] + Sendable]` in stream.cone (the client's EventStream.events type, so a relay is `HttpResponse.events(es.events)`).
   Adapter: `async fn eventPieces(var events: EventGen) yields fn(back: Option[IoBuf]) PieceItem` loop: `await events.next()`;
   Ok(ev) -> `var text = String(); ev.encodeInto(&mut text);` IoBuf.tryMake(text.len()) (None -> yield Err(AnyError.from(BodyError.failed(httpclient.Failure.make(httpclient.Stage.Limit, 0u32, ErrorKind.TooLarge, "..."))))  as stream.cone limitError does) then b.append(text.view()); yield Ok; Err(e) -> yield Err, return; None -> return. One event = one piece (heartbeat can never land inside).
2. serverexchanges.cone: startWalk(.., beat: Option[Duration]) sets r.beat, and host `beats = true` when beat is Some.
   `fn parked(self:&mut, stream, rid) bool`: if !beats return false; record with r.rid==rid && r.beat Some(d) -> r.beatAt = Some(now+d); true.
   walkStep: at entry `if beats { clear r.beatAt }` (after the live check). nextDeadline(): currently `if !timed {return best}`; make it `if !timed && !beats`, only use h1By when timed, and also consider each stream's beatAt. expire(): call `self.beat(sc, host, now)` BEFORE the `#if MUT_NO_REQUEST_DEADLINE ... if !timed {return;}` block. `fn beat`: if !beats return; collect streams with beatAt<=now and walking and held none; unless protoClosed: build IoBuf from sse.comment("ping") via IoBuf.tryMake (None: skip), `offerPiece(sc, stream, piece)`; refused (Some) -> drop it; re-arm beatAt = now + d. (Walk is parked in `await body.next`, so a whole comment piece between pieces is safe on H1 chunked, H2, H3.)
   Mutant idea: MUT_BEAT_SPLIT = heartbeat written INSIDE an event (design says impossible by construction; the test interleaves heartbeats with large events and checks the client's parse). A realistic mutant: heartbeat sent while a piece is held (`held` Some) or without `beatAt` clear -> or "no heartbeat" (test: quiet stream gets comment, busy stream none).
3. xWalk in routedserver.cone (~738) and h3endpoint.cone (~1187): before `await body.next(..)`: `if hx.parked(stream, rid) {self.setTimer();}` (ConnActor: hx is a field, plain call; H3: hx is Option, use `match &mut hx`, and H3 needs a small timer-arm fn like the wake computation in `settle()` ~line 990-1022: takeConn, a.pollTimeout(), putConn, h.nextDeadline(), tm.set/clear). The timer loops (routedserver timerLoop ~530, h3endpoint ~830) already call hx.expire(...) and then turn()/drive(), which write the queued heartbeat.
4. Tests (new files in packages/actorhttp/tests, model on tests/events.cone: queue route, HttpClient.standard(), client.events / client.stream, Gate actor; and tests/routedh2.cone for HTTP/2 over TLS certs ../../../../../tls/tests/certs; h3driver/tests/routedh3.cone for H3): (a) feed with named event+id+retry, via HttpResponse.events, checked through client events (show()); (b) heartbeat: quiet stream read raw with client.stream sees ": ping" chunks, a busy stream none; (c) heartbeats interleaved with large events (e.g. 200 KB data), client Reader parse intact; (d) relay: handler fetches /events with client.events and answers HttpResponse.events(es.events), read through client events on H1 and H2 (H3 in h3driver if reachable); (e) client leaving: the source generator dropped (Leaving final counter as events.cone); (f) messages per event: see how tests count messages (grep "messages" in tests/eventstage.cone / bodypieces) else say not done. Bless .out after checking by hand. Add test name to congo.toml `quiet` only if timing-sensitive.
5. Docs: actorhttp.cone header comments (A STREAMED RESPONSE BODY section mentions sized/stream; add events+heartbeat), responder.cone comments; update tests/bodyevents.cone + events.cone to use HttpResponse.events instead of test-local eventPiece (row 1136's note: "until item 2 is built"), check `.out` unchanged.
6. Finish per protocol: merge origin/master, run actorhttp package tests (congo test in packages/actorhttp, through loaded-run -LrBuild) and h3driver, push, `gh pr create --base master`, body ends with the Claude Code line; commit messages end with `Co-Authored-By: Claude Sonnet 5.5 <noreply@anthropic.com>`. Reach: actorhttp, h3driver (and anything importing actorhttp's HttpBody - none). Write C:\src\zz-lanes\3696\result.json last.

## Judgement calls so far
- heartbeat comment text ": ping" (the sse test's own); heartbeat <=0 treated as none; Streamed gets a `beat` field instead of a new HttpBody variant.
- Heartbeat timer rides the existing nextDeadline()/expire() hooks, independent of `timed`.
