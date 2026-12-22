# HANDOVER, lane 5465, row 1519 (ratelimit). Read C:\src\zz-lane-checkpoints\lane-5465.md first (current), then row-1519-design.md.

Worktree C:\src\cone-wt-5461, branch lane5461-ratelimit. Run helper: `pwsh -NoProfile -File C:\src\zz-lanes\5465\env.ps1 <log>.log test [name] [--bless]`
(copy it to a lane folder of your own and change the -LrLane number and log folder; it sets CONEC/CONESTD/CONE_DEPS/LIB, cd packages\ratelimit, runs congo through loaded-run).
No `sed -i`/python file writes in the shell (hook): use Edit/Write.

DONE and passing (5 tests, congo test): src core/bucket/window/combine/retryafter/shared/keyed; tests bucket(63) window(35) combine(32) retryafter(21) keyed(34).
WRITTEN, NOT YET RUN: tests/threads.cone (8 threads x 100,000; needs tests/threads.out "N checks passed": 3 rounds x 6 checks = 18 -> `18 checks passed`; compile errors likely: Shared[TokenBucket] in a Job struct moved to threads (Sendable?), `List[thread.Thread[u64]]`, `each t in ts.drain()`, `sync.futexWait` needs `import sync`, Atomic from sync or core).
TO DO: tests/acquire.cone (100 actors, 2 workers, real clock, steps >=50 ms; pattern packages/aio/tests/lonesleep.cone; add "acquire" and "threads" to `quiet = [...]` in congo.toml if timing-sensitive); examples/ (http server 429+Retry-After; client pausing on 429; look at packages/actorhttp/examples/serve.cone and httpclient); //! guide in src/ratelimit.cone and /// on public items (Shared etc. have them; check TokenBucket/others); doc/manual/lib-ratelimit.html (style lib-time.html) + lib-index; doc/library catalogue line + `python tools/library/check_catalogue.py`; `C:\src\factory\tools\names-check.ps1 C:\src\cone-wt-5461`; full `python tools/congo/test_congo.py --jobs $env:PYTHON_CPU_COUNT` via loaded-run; merge origin/master; PR listing every public name with reason; result.json; quality-pass.md.
Mutant (brief asks for none, but a silent failure deserves one): e.g. make All.reserve skip the peek-first; the combine test "all: the bucket takes nothing" must fail.
Judgement calls so far: see checkpoint file.
