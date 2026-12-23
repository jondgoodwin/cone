# Row 1707 part B: sites refused by the receiver half (`reshapeAskVirtualRecv = 1`), lane 5978

Compiler: this branch, `build\x64-release\conec.exe`. Sweep: `congo check` of every package (198 with a `congo.toml`),
`C:\src\zz-lanes\5978\sw\summary-a.txt` and `a-<pkg>.log`. Suite: `build/suite-5978-1.log` (3119 scenarios, 16 failed).
Every refusal is Error 1339 (ErrorShapeReshape). Cause for all: a call through a trait object, closure or function value whose
receiver is reached through a shared path (`self: &`, `self: &mut`, `&Option[Uni[..]]`, a local of an async frame) is asked as
a lent owner it may replace. `&mut` is shared, so one holder is not proven; `&uni` proves it. `&` read-only paths prove nothing either.

**History note (lane 6049):** from here to "Judgement and conversion" is lane 5978's first record, kept as it was; "none judged yet" and the "open questions" were
answered by design chat's ruling of 23 Dec 09:4x, and every site was then judged one holder (the sections "Judgement and conversion" and "Left refused" below are current).

Not refused: every other package (0 errors, 190 packages checked clean), `samples/oslayer`, `tools/congo` (not re-run: not changed since part A, which was clean).
pegasus3d not run yet.

## Packages (the checker stops at the first failing package of a dependency chain; chatapi, h3driver, httpdecode fail only because they build httpconn)

| package | file:line | what |
|---|---|---|
| httpconn | clientconn.cone 184 201 202 203 250 565 566 629 748 808 | `l.isOpen()`, `l.givesRecords()`, `l.failureText()` ... on `case let &Some(l)` of an `Option[Uni[Layer]]` (read-only `&` path) |
| httpconn | serverconn.cone 201 218 219 220 264 573 749 750 838 947 973 | the same on the server side |
| httpconn | driver.cone 519 521 588 595 596 597 610 1131 1170 1258 1263 1512-1515 1642 2289 2432 | `lay(c).isOpen()` / `.pending()` / `.alpn()` ... (`lay(c)` returns `&Layer` out of `Uni[Layer]`) |
| httpclient | client.cone 235 242 343 630 | `h3.takesRequests`, `h3.hasRoom`, `wire.h3.live()`, `wakeAt()` on `Uni[Http3]` (`self: &` for 242, 343) |
| actorhttp | h3adapt.cone 26 50 52 74 84 86 88 90 104 115 127 137 139 141 143 145 147 149 | `conn.isOpen()` etc. on `Uni[H3ServerConn]` / `Uni[H3ClientConn]`, all `self: &` methods |
| actorhttp | stream.cone 92, serverexchanges.cone 132 | `await inner.next(..)` / `input.next(b)` on `Uni[AsyncTwoWayGenerator + Sendable]` |
| actorhttp | responder.cone 367 | `await events.next()` on `Uni[AsyncIterator + Sendable]` |
| actorhttp | clientquic.cone 24 | `c.connect(..)` on `Uni[H3Connector]` |
| archivestage | extractor.cone 145 | `await g.next(b)` on `Uni[AsyncTwoWayGenerator + Sendable]` |

The full suite log has the first 39 only for each package; the real count for httpconn/httpclient/actorhttp is larger and is only seen after each is converted (they build in that order).
Judgement one holder / second holder: **none judged yet.** The sites are mostly `self: &` read-only reads of a `Uni[..]` field held in a struct, which the code writes as a
single owner. Nothing seen so far has a second holder; the conversion is the signature of the reading methods (`self: &uni`) or reaching through `&imm`, which
callers that hold a `&` cannot supply: that is the open question below.

## Tests (suite-5978-1.log)

| test | state |
|---|---|
| closure_dynamic, ref_owner_field, collection_closure_holds_owner_success | converted (`&mut` -> `&uni` on the receiving method/function), pass (`build/conv1-5978.log`) |
| closure_field_call | `press`, `viaMut` converted; `viaRef(b: &Button)` calling `b.shared(x)` (`Rc[imm, fn]` field) still refused (33:67). `&imm Button` is refused at the caller (`var b`: Error 1034); `&uni Button` makes later `&uni b` calls fail (Error 1168: b holds a borrow of itself) |
| collection_flow_closure_holds_owner | reject, 3 -> 4 diagnostics: `Engine.say(self: &mut)` calls `self.twin()` (26:93). Keep `&mut`, new count |
| collection_flow_reshape_global, _global_param, _handed_trait, _virtual_result, _view_shared_path | reject counts 7->8, 6->7, 16->17, 8->9, 18->19: one more diagnostic each at the call through the held `Uni[imm, fn]` / `Rc[mut, Firster]`; `collection_flow_reshape_global` also has the `//~ "points into a 'var' global"` annotations at 53 now answered by the receiver message instead: re-annotate |
| collection_flow_shapekeeping_held | 7 -> 10, annotations at 47, 56, 69 now also refused for `Uni[Hook]` receiver |
| region_flow_owner_kinds | 15 -> 21 |
| concurrency_async_gen_drop_moved | `await input.next(g)` on a `var input: PieceGen` (`Uni[AsyncTwoWayGenerator + Sendable]`, a parameter of an async fn): refused, "through a path other references share". The receiver is an async frame local; not convertible by a test edit. See open questions |
| concurrency_import_actorhttp | the packages above |
| trait_vref_final | `d.look()` with `d = c` a second `Tally[mut, App]` owner of the same value: **two real holders** (`c` and `d`) in a test about counted owners; `look(self: &)`. Reported, not convertible without losing the test |
| trait_vref_owner_nested | 13 sites: `first.show()` with `first: Guni[ShowN]`/`Grc[mut, ShowN]` in `show(self: &)`. Replacing `show(self: &)` by `&uni` in the trait and impls gives Error 1056 (the `Grc[mut,..]` owners and list elements cannot call a `&uni` method) |

## Open questions for design chat (the conversion does not fit one spelling)

1. A read-only `self: &` method that calls a read-only method of a `Uni[Trait]` field (`isOpen`, `show`, `look`: most of the 80 package sites, 13 in trait_vref_owner_nested):
   the receiver is a `&` path, and `&` can lie behind an `Rc[mut]`. The code has one holder in fact, but no spelling proves it: `&uni self` rejects callers that
   hold `&`, `&imm self` rejects `var` locals. Choosing between (a) `&uni` on the whole read API of httpconn, h3adapt, (b) a way to say "no shared owner above" for `&`,
   (c) leaving the sites refused, is a design decision.
2. An async-frame local `Uni[..]` receiver (`await g.next(b)`: archivestage, actorhttp, 3 tests) is refused as "a path other references share": a design finding
   (the local is one holder; the frame is the shared path) before any code edit.

# Judgement and conversion (lanes 5995 / 5999 / 6004 / 6013, row 1714)

Design chat's ruling of 23 Dec 09:4x answered both open questions above: the proof is carried from the owner down (`&uni`), and an async-frame local is one holder
(checker fix, `pwIsAsyncFrameSelf`, flowpath.c). Every site below is **one holder**; none is a second holder in package or pegasus3d code.

| package | sites | judgement | done |
|---|---|---|---|
| httpconn | clientconn, serverconn, driver (the `Uni[Layer]` reads: `isOpen`, `givesRecords`, `lay(c)`...) | one holder: the Layer is a field of the connection, which the driver owns | the connection readers, `lay`, ServerProto/ClientProto read methods take `&uni` from the owner down (trait `Layer.isOpen` stays `&`) |
| httpclient | client.cone 235 242 343 630 (`Uni[Http3]`), core.cone `ClientCore.next/on/...` | one holder: the core is the client's own field | `ConnFacts`, `Wire` and the core's methods take `&uni`; tests coredrive/origindrive pass `&uni r.fk` |
| actorhttp | h3adapt (`Uni[H3ServerConn]`/`Uni[H3ClientConn]`), clientactor | one holder: each adapter holds its connection alone | adapters' wrappers `&uni`; clientquic/clientactor pass the connector `&imm` (it is an `Arc[imm, Uni[H3Connector]]`: nothing reshapes it) |
| actorhttp | stream.cone 92, serverexchanges.cone 132, responder.cone 367 (`await x.next(..)` on a frame local) | one holder: only the body reaches a frame's locals | cleared by the checker fix, no source change |
| archivestage | extractor.cone 145 | the same frame local | cleared by the checker fix |
| h3driver | tests h3actors, h3endpoint, h3value, listenerbusy (`&Uni[H3Connector]`, `&Uni[H3Acceptor]`, `&Uni[ClientProto]` parameters) | one holder (a test's local owner, or `Arc[imm, ..]` shared across threads, nothing reshapes it) | `&imm Uni[..]`; `roomDyn(&uni dyn)` |
| chatapi, httpdecode, h3driver src | (fail only because they build httpconn) | | clean now |
| tests: closure_dynamic, ref_owner_field, collection_closure_holds_owner_success, closure_field_call, trait_vref_owner_nested, trait_vref_final | | converted to `&uni`; closure_field_call's `viaRef` takes a local counted owner of the closure (`let keep = b.shared;`) | pass |
| tests: trait_vref_owner_counted (new), closure_field_call_reject (new) | the `&mut`/counted-owner forms | kept as reject cases (the hole in test form: two counted owners of one value, a `Grc[mut]` owner) | 6 and 2 diagnostics |
| reject tests with new counts | collection_flow_closure_holds_owner 4, _reshape_global 8, _reshape_global_param 7, _reshape_handed_trait 17, _reshape_virtual_result 9, _view_shared_path 19, _shapekeeping_held 10, region_flow_owner_kinds 21 | each extra diagnostic is the receiver ask at a call through a held virtual | annotated |

## Left refused: a closure BODY that calls a captured `Uni[fn]` (open finding, not a second holder)
`packages/sqlite/src/sqlite.cone:728` (`transactIn[T]`: `fn(c: &Conn) [var w = work] ... { ...; let r = w(c); ... }`) and
`C:\src\pegasus3d\accounts\src\accounts.cone:1503` (the same shape with `&uni Ops`). The call is a closure body calling a captured `Uni[fn]`; the
checker counts the closure's own environment as a shared path (the body is reached through a `&`/`&mut` of an owner it cannot see: the closure may be held in an
`Rc[mut]`), so the captured function could replace the closure that owns it. There is no second holder in the code: the closure is made, handed to `submit`, and owned once.
No spelling in the language proves that for a closure body (no `&uni` on a closure's self), so it needs design chat: the frame ruling's reasoning (only the body reaches
the environment while it runs) fits only where nothing can hold the closure through a shared owner. It breaks sqlite's tests txn, panictxn and examples tour, preparecost,
and in pegasus3d `pegasus`, `pegasuscore`, `pegasusserver`, `worldstore`, `accounts`, `accountservice` (`summary.txt` below). Pinned as reject cases 5 and 6 of `trait_vref_owner_counted`.

## Counts and sweep coverage (lane 6036)
The checker stops at 39 errors per compile, so the first sweep could not count httpconn beyond 39 (its sites by file are the ones in the first table; the
verify logs `build/chk-httpconn-a.log` ... show it shrinking as readers were converted). With httpconn converted, httpclient had 4 refused sites
(`build/chk-httpclient-a.log`) and actorhttp 32 errors (`build/chk-actorhttp-a.log`, 19 of them 1339). Every package's source, tests and examples are covered by
`congo test --no-run` (200 packages: `build/sweep13.sum`, `build/r6-<pkg>-sw.log`), and the compiler's own `test/cases`, `doc/manual/examples` (the suite's
"explain examples") by `test/run.py` (`build/suite-6036.log`). `samples/oslayer`, `samples/webgl` and the Cone Congo (`tools/congo`): see the sweep lines below.
Sweep lines (lane 6036, branch compiler): `samples/oslayer` `congo check` clean (`build/sw36-oslayer.log`); the Cone Congo `congo.py build` in `tools/congo` builds (`build/sw36-congo.log`);
`samples/webgl` has no trait object, closure or `Uni[..]` (grep), so no virtual call to refuse; it is a wasm-target sample `conec --checktree` alone cannot emit (Error 1002, `build/sw36-webgl.log`), not a refusal.
