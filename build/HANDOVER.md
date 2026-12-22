# HANDOVER, lane 5348, row 1643 (Windows HTTP tail stalls; report)
Brief: C:\Users\jondg\MyDrive\Incubator\Cone\Briefs\row-windows-tail-stalls.md. Design chat: trace on master (1623 merged nothing).
Worktree C:\src\cone-wt-5348, branch lane5348-tail-trace (from master 759d552ab = the official compiler; compiler copied into build\x64-release).

## Done
- Read the runtime: idle() (actors.cone ~5946) -> spin -> pollerPark (poller.cone ~777; the role holder waits in
  GetQueuedCompletionStatusEx with an ms timeout, thread raised to PRIORITY_HIGHEST) or futexPark (~6075, timed futex wait).
  Socket completions (aio) arrive on the WORKER PORT (IOCP); only the poller-role holder (a parked worker) waits there;
  busy workers busyPoll(0 ms) every injectEvery(61) turns, spinners on each spin step, the monitor (500 us tick, high-res
  waitable timer) does portGap -> wakes a sleeper to take the role, or polls itself. Windows: 8 workers, spinCap 4.
- Wrote the trace (committed, WIP, not yet compiled clean): actors.cone block "SCHEDULER TRACE (row 1643)" before `fn die`;
  env CONE_SCHED_TRACE="<prefix>|<secs>" -> per-thread ring (2M events x 16 B: QPC tick, kind<<56|arg); a dump thread writes
  <prefix>-<n>.bin (n = worker index, monitor last) after <secs>. Header = 8 u64: magic, QPC freq, QPC at dump, unix ns at
  dump, count, cap, idx, nthreads; then events oldest first. Kinds: 1 busy begin, 2 busy end (arg turns), 3 long turn >200 us
  (arg ticks, stamped at its end), 4/5 spin begin/end (arg 1 = found), 6 futex park begin (arg ms), 7 park end, 8 port wait
  begin (arg ms), 9 port dequeue (arg got<<32|ms), 10 wake sent (arg target worker), 11 port break posted, 12 monitor tick
  (arg us since the last), 13 monitor find, 17 poller park begin. Hooks: runActor, spin, idle, wakeClaim, monitorMain,
  workerMain (trAttach), poller.cone portWait/portBreak.
- CONE_TIMER_RES (any value) -> timeBeginPeriod(1) at startWorkers (LoadLibraryA winmm); local test only, for step 4.
- The harness warms 10 s then runs 30 s: use secs about 48. 2M events per thread may wrap: compare count and cap in the header.

## Next
1. Build: `pwsh -NoProfile -File C:\src\factory\tools\loaded-run.ps1 -LrLane 5348 -LrCores 2 pwsh -NoProfile -File C:\src\zz-lanes\5348\build-b1.ps1`
   (builds the b1server.cone copy in C:\src\zz-lanes\5348\b1 against the worktree's packages; `-- x` makes it exit at once;
   the exe is under C:\Users\jondg\.congo\lone\b1server-*\...\release). The last build stopped only on the TimeBeginPeriod alias
   (fixed in the working tree: `alias TimeBeginPeriod = &fn @c (ms: u32) u32;`). Expect more compile errors in my block (untested
   Cone: `Array[u64, 8]() <- fill`, `cstr.fromPtr`, pointer arithmetic `p + usize.from(at)`, `(p + 2)`, unused thread handle).
   The Bash hook here blocks in-place file rewriting by script: use the Edit tool.
2. Copy the exe and libssl/libcrypto dlls (from C:\src\zz-winhttp-1513\cone-sys) to C:\src\zz-winhttp-1513\cone-tr\. Make a run
   script from C:\src\zz-winhttp-1513\run.ps1 with arms cone-tr (env CONE_SCHED_TRACE=C:/src/zz-lanes/5348/tr/T|48) and
   cone-tr-res (also CONE_TIMER_RES=1); servers on cores 0-7, oha on 16-23. Quiet run through `loaded-run.ps1 -LrTimed -LrLane 5348`
   (in a dispatcher run: a timed-request.json, outcome checkpoint, timed true; quiet true with measures and whyQuiet, maxRunMin 20).
3. One traced round (run.ps1 -Trace gives oha --db-url and t0-epoch-ms; tr.py there finds the bursts). Align QPC to unix time with the
   header. For at least 20 bursts say what each worker was doing across the stall (state, duration), and look for long gaps between
   port dequeues (kind 9) and monitor tick gaps (kind 12).
4. Timer test: 3 rounds each way interleaved (CONE_TIMER_RES unset/set), 256 connections; p99.9, p99, bursts per second.
5. Name the code (file, line) or the 2-3 candidates; if the trace is not small and free when off, leave it on the branch and say so.
   If merging: b1 req/s with the variable unset against master, 3 rounds, within 2%.
6. Report to C:\Users\jondg\MyDrive\Incubator\Cone\Ruminations\row-1643-report-2026-12-21.md; result.json outcome report; run quality-pass.md.

## Hypotheses to separate (from reading, none measured)
(a) the 15.6 ms tick: the monitor's wait and the port's timer are high-resolution; futexWaitTimeout and the main thread's 50 ms
sleep are tick-rounded but not on the hot path. (b) completions sit in the port with nobody polling: all workers busy, busyPoll only
every 61 turns and the monitor's tick. (c) the client: oha on 8 cores at 96-98% CPU. Kinds 9 and 12 separate (b); the same run
against hyper at a matched rate separates (c).
