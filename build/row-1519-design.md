# Row 1519 design: package `ratelimit` (written by lane 5461)

## As it is
- No rate limiter package. `sync.Semaphore` bounds concurrency only. netmsg's token bucket is NOT a separable piece: it is
  three inline lines of state (`fullAt`, `burstTokens`, `interval()`; netmsg/src/connectioncore.cone ~103, 978, 1081) tied to
  its good/bad rate controller, with i64-ns interval truncation (1e9/30). Step 0 answer: not lifted; netmsg left alone
  (switching would change its pacing arithmetic, its tests pin that to the ns, and the PR then reaches netmsg's whole gate).
- `time.Clock` (struct, `now(&)`, `advance(&uni, d)`, `synthetic`). aio's `sleep(d)` / `sleepUntil(at)` return
  `actors.Awaitable[Result[void, IoError]]` driven by the workers' timers, which are on the REAL steady clock only.
  `await` is legal only in a behaviour (Error 1270), so an Awaitable cannot loop: `acquire` must RESERVE at call time and
  hand back ONE sleep (Go's `Reserve`).

## As it will be (all new, package `ratelimit`, deps time, sync, collections, aio, actors, calendar)
Pure parts (no lock, no clock; time is a parameter `now: Instant`, a `&uni` self):
- `enum Grant { Granted; After(Duration); Never }` : result of check/reserve. `Never` = can never be granted (n above the
  burst/limit, or rate 0 with too few tokens): the return type shows it, nothing waits forever.
- `trait Limiter { check(self:&uni, now, n) Grant   // takes n if available now, else takes nothing, says wait
                   reserve(self:&uni, now, n) Grant // takes n always (if it can ever be granted): Granted=go now, After(d)=go after d
                   available(self:&, now) u32       // whole permits grantable now
                   fresh(self:&) Self }             // same kind and settings, empty state (Keyed makes one per key)
- `TokenBucket` (rate per period, burst), `SlidingWindow` (limit per window), `All[A,B]` (`all(a,b)`, nests for more),
  `PauseUntil[L]` (`pauseUntil(at)`, `pauseFor(now,d)`), plus `parseRetryAfter(text, nowUtc: Timestamp) Result[Duration, RetryAfterError]`.
Shared parts (what programs hold; state behind `Arc[Mutex, ...]`, copies are other owners of one state):
- `Shared[L]`: owns the Clock (inside the lock). `check(n) Grant`, `acquire(n) Result[Awaitable[Result[void,IoError]], Refused]`,
  `available() u32`, `update(f)` (to pause an inner PauseUntil), `advance(d)` (synthetic clock test hook). This is the brief's
  three-method surface; the trait under it is the pure core, so `all`, `Keyed` compose with no virtual references.
- `Keyed[K, L]`: `check/acquire/available(key, ..)`, `evictIdle(olderThan) usize`, `len()`, `refusedKeys() u64`, cap default 100,000.

## Why this way
- Integer maths: tokens in units of 1/periodNs token (refill = rate*dt exactly, no float, no drift); a gap past the time to
  fill clamps to burst BEFORE multiplying, so a year cannot overflow. Window: ring of grant instants.
- Debt (negative tokens) = reservation, FIFO among waiters, gives acquire its single sleep. `all` reserves in every part at
  now and waits the max: conservative (a fast part's slot is reserved earlier than used), never over-grants. `check` on `all`
  tests every part first and takes only if all grant: a refused permit takes nothing.
- One mutex around the whole composite (not one per part): atomic across parts, cheap, simple. Documented; not measured.
- GCRA not used as the bucket: debt-in-tokens expresses burst, available() and partial n directly; same behaviour.
- Alternative rejected: trait with acquire() on every limiter + trait objects for `all(a,b,...)`: needs virtual refs to
  generic Awaitable-returning methods and a lock per part; acquire can't loop anyway.

## Choices the brief doesn't make (mine, listed in the report)
Names `Grant`, `Shared`, `Refused`, `RetryAfterError`; `reserve` and `fresh` as extra trait members; acquire's nested Result;
`all` takes two (nest for more); acquire tested with the real clock (timers can't follow a synthetic clock), exact tests on check/reserve.
