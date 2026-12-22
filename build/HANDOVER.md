# HANDOVER, lane 5461, row 1519 (ratelimit)

Worktree C:\src\cone-wt-5461, branch lane5461-ratelimit (base origin/master 312d9de8a). Compiler copied from the official
one (same base) into build\x64-release; env to set before congo: CONEC, CONESTD = build\x64-release\{conec.exe,conestd.lib},
CONE_DEPS=C:\src\cone\deps, LIB += C:\libs\SDL3-3.4.16\lib\x64;C:\src\cone\deps\openssl;C:\src\cone\deps\ngtcp2.
Run: `pwsh -NoProfile -File C:\src\factory\tools\loaded-run.ps1 -LrLane 5461 -LrCores 2 python C:\src\cone-wt-5461\tools\congo\congo.py test` in packages\ratelimit (verified working for packages\retry).
Design page: C:\src\zz-lane-checkpoints\row-1519-design.md (read it first; it was reviewed by a fresh agent, see below).
NOTE: do NOT write files with python/shell redirection that truncates (a hook blocks it): use the Write/Edit tools.

## Done (uncompiled, not committed-tested)
packages/ratelimit/{congo.toml, src/ratelimit.cone (root, imports only; no //! guide yet), src/core.cone (Grant enum, Limiter trait
with peek/reserve/available/fresh and default check, laterGrant, ceilDiv), src/bucket.cone (TokenBucket perSecond/per, units of
1/periodNs token, debt = reservation)}. NONE HAS BEEN COMPILED YET: expect syntax fixes (strict suffixes, trait/self permissions,
`Self` return of `fresh`, default method in trait, match forms, whether `Instant`/`Duration` imports in non-root files work: only
the root imports, files share the module).
## Findings
- netmsg's bucket is inline in connectioncore.cone (fullAt/burstTokens/interval ~103,978,1081), tied to its rate controller: NOT lifted, netmsg left alone (say so in PR).
- Timers (aio.sleep(d), aio.sleepUntil(at); both Awaitable[Result[void, IoError]]) are real-steady-clock only: the synthetic Clock cannot drive them. acquire tests: real clock, >=50 ms steps; exact tests on peek/reserve/check with Instant.fromNanos. aio.sleep(Duration.zero()) is Ok at once (use for Granted).
- `await` only in a behaviour: acquire = reserve at call time + ONE sleep. Return type `Result[actors.Awaitable[Result[void, IoError]], Refused]`.
- Test pattern: aio/tests/lonesleep.cone (actor with `pub async fn run`, actors.configure(actors.Options(workers: 2u32)), Channel to main, testing expect*/done(); `.out` is "N checks passed").
- Sharing: `Arc[Mutex, T]`, borrow `(&uni *c).field` takes the lock (sync/tests/lockperm.cone, sync.cone guide). Dict API (collections): getUni, insert, remove(key), len, keys(); `&mut` self (check). calendar.parseHttpDateAsOf(text, now: Timestamp) gives a Timestamp for the HTTP-date form of Retry-After.
- Review of the design by a fresh agent: unmet = acceptance 2 (100 actors on 2 workers, no worker busy: e.g. count worker use / assert finish times; actors.timerStats may help), 3 (8 threads x 100,000 attempts on one bucket, synthetic clock, exact = burst + rate*elapsed), 4 (examples), 5 (doc page doc/manual/lib-ratelimit.html + lib-index + doc/library catalogue line: run `python tools/library/check_catalogue.py`; PR lists every public name); Keyed cap test; `all` is 2-ary (nest for more). Owner-level calls to list as judgement calls in the report: pure Limiter trait + Shared/Keyed wrappers instead of the brief's single trait with acquire; acquire reserves at call (a dropped awaitable still consumes permits); `all` reserves each part at now and waits the max (conservative); one mutex per composite, not measured; names Grant/Shared/Refused/RetryAfterError. Run `C:\src\factory\tools\names-check.ps1 C:\src\cone-wt-5461`.

## To do, in order (test-first; save the log of the first failing run on master/without the code in the checkpoint)
1. Tests (packages/ratelimit/tests, .out blessed after hand-checking): bucket exact ns (burst then rate; clock not moving; a year; n>burst Never; rate 0; reserve queue), window (boundary exactly), all (refusal takes nothing), keyed (cap 100000 default + settable, refusals counted, evictIdle), pauseUntil from both Retry-After forms (delta seconds and HTTP date), threads (8 x 100,000), acquire (100 actors, 2 workers, real clock), examples built and run.
2. Compile core+bucket; then write: SlidingWindow (ring of (ts,n); plan(now,n)=earliest T>=max(now,lastTs); boundary: entry expires at ts+window exactly), All[A,B] + all(a,b), PauseUntil[L] (+pauseFor), parseRetryAfter(text, nowUtc) Result[Duration, RetryAfterError], Refused, Shared[L] (Arc[Mutex, {lim, clock}]: check(n), acquire(n), available(), update(f), advance(d)), Keyed[K, L] (cap default 100000, refusedKeys(), evictIdle(olderThan), len()).
3. Examples: per-client limit in an http server answering 429 + Retry-After; client limiting its own calls and pausing on 429 (look at actorhttp/examples/serve.cone and httpclient for APIs).
4. Docs: //! guide in root with compiling example; /// on every public item; doc/manual/lib-ratelimit.html (style of lib-time.html) + lib-index; library catalogue line + check_catalogue.py; note "distributed limiter not offered".
5. congo test in packages/ratelimit, then full test_congo.py (`python tools/congo/test_congo.py --jobs $env:PYTHON_CPU_COUNT` through loaded-run), merge origin/master, PR (body ends with the Claude Code line; commits end with Co-Authored-By line), result.json, quality-pass.md.
