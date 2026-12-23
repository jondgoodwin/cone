# Row 1707 part B: sites refused by the receiver half (`reshapeAskVirtualRecv = 1`), lane 5978

Compiler: this branch, `build\x64-release\conec.exe`. Sweep: `congo check` of every package (198 with a `congo.toml`),
`C:\src\zz-lanes\5978\sw\summary-a.txt` and `a-<pkg>.log`. Suite: `build/suite-5978-1.log` (3119 scenarios, 16 failed).
Every refusal is Error 1339 (ErrorShapeReshape). Cause for all: a call through a trait object, closure or function value whose
receiver is reached through a shared path (`self: &`, `self: &mut`, `&Option[Uni[..]]`, a local of an async frame) is asked as
a lent owner it may replace. `&mut` is shared, so one holder is not proven; `&uni` proves it. `&` read-only paths prove nothing either.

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
