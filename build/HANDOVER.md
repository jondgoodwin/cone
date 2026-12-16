# Row 1553 handover (lane 4690)
Worktree C:/src/cone-wt-4690, branch fix-flaky-3 (from origin/master 7a1b48cbf). Scratch/logs: C:/src/zz-lanes/4690.

## How to run loops
PowerShell tool only (bash tool: loaded-run refuses "nested"). ONE loop per package at a time (parallel loops collide on the test exe).
env: CONEC=C:/src/cone/build/x64-release/conec.exe ; for actorhttp also CONE_DEPS=C:/src/cone/deps and
LIB=C:\libs\SDL3-3.4.16\lib\x64;C:\src\cone\deps\openssl;C:\src\cone\deps\ngtcp2;$env:LIB (else exitfetch is "skipped, needs tls").
cd packages/<pkg>; pwsh -NoProfile -File C:/src/factory/tools/loaded-run.ps1 -LrBuild -LrLane 4690 python C:/src/zz-lanes/4690/loop.py N <test> <tag>
(prints "<test> <tag>: f/N failed", failing outputs in fail-<tag>-<test>-<i>.txt). 60 runs ~ 2.5 min; run in Start-Process background with log file, poll with `until grep -q failed log` (<4 min).
Load runs (no -Lr switch) wait for gates up to an hour; loadloop.py N test tag burners exists (do not use 24 burners).

## Done (uncommitted changes committed in the handover commit)
1. heldcancelacross (actors): TEST fault #1: the "idle between tries" expect passed an extra time whenever a try didn't cross -> "8 checks passed". Master quiet: 11/60 fail (logs heldcancelacross-m60.log, fail-m-heldcancelacross-*.txt, all "+8 checks passed"). Fixed in tests/heldcancelacross.cone (expect only on failure).
2. heldcancelacross LIBRARY fault #2 (real, rarer): actors.cone park path (~line 5990): after the park bit is published the re-check (anyWork / sweep) did not look at (*ts).cancelIn, so a cancel note pushed by heldCancelAt between the step and the publish got no wake -> entry left live ("a clear across workers leaves no entry" / "an earlier move ... one entry, not two"). Fix: cancelIn check added to that condition. Natural rate with test fix: 1/60 and 1/240 (hca-pre240.log, fail-pre-heldcancelacross-154.txt). Mutant (2 ms sleep after `let due = timersNext();` in park path, debug only): master 6/20 fail (the "one entry, not two" check); with fix 0/40 (logs: mutant loop output above; re-run to record paths if the report needs them: tags mutant / mutantfix).
3. closecompletion (aio): LIBRARY fault: aio final() counted awaitsPending right after actors.waitQuiet, while a worker was inside the port's hook (blocked on the closing entry's lock, then answering the receive). Fix: waitHookIdle() (hookBusy==0, 5 s bound) + waitQuiet again before the count (aio.cone final()). Natural rate: quiet 0/60 (cc-m60.log); only under gate load. Mutant (debug sleep 100 ms at top of udpAnswered when iocore.testTakeDownsHeld()!=0): master 10/10 fail with "ended with 1 awaited operation pending", "receive answered" missing (C:/src/zz-lanes/4690/cc-master-mutant.txt); with fix + same mutant 0/10; fix without mutant 0/40 (tag head).

## Left
- exitfetch (actorhttp, also exitorfetch): NOT investigated to a cause. Quiet 0/60 (exitfetch-m60.log), exitorfetch 1/60 was a build collision (not real). Needs: where the 3 comes from. Lead: main returns right after `ready` is sent, so actors.waitQuiet in actorhttp final() can return while the fetch is mid-flight (resolve/connect op pending, no actor active); ops started after programOver / after endLatched (actors.cone ~7010: endAbandoned counted for replies dying unanswered after latch; awaitsPendingNow = open + endAbandoned) add counts. Next: get the failing case (loop under load, or a mutant sleep in the fetch/resolve path), temporarily expose opsStarted/opsEnded/opsDoubled/endAbandoned in a debug print to see which 2 extras. Fix library (not the test; accepting 1 or 3 is not a fix).
- Then: remove all debug mutants (none remain in the tree now; verify `git diff` shows only the 3 intended edits), run whole aio, actors, actorhttp packages green on Windows (congo test, via loaded-run -LrBuild), exitfetch on Linux via linuxq (push head first), merge origin/master, PR (one PR for all three, body: per test rate before/after and which side was wrong), quality-pass.md, result.json (outcome pr, checks table, left).
- Before-and-after rates for the report: heldcancelacross 11/60 -> run 60+ after (fixed-60 gave 1/60 only from the library race, now fixed; re-run 100 on head); closecompletion natural rate unknown (0/60 quiet, nightly-gate only) - say so, evidence is the mutant.
- Also consider a note in actors/tests/heldcancelacross.cone header / aio doc about the final() wait.

# Lane 4697 additions (exitfetch cause FOUND; fix not written)
WARNING: tree has temporary debug lines, all marked `// DBG` (grep -n "DBG" packages/*/src/*.cone): actors.cone dbgCount, aio.cone
dbgLine/dbgWhat/takeRec print + the dbgLine in final(), actorhttp.cone final() prints + `import thread; // DBG`. REMOVE ALL before PR
(the aio final() fix waitHookIdle+waitQuiet and the other 3 intended edits stay).
Cause (debug counts printed at q1..q4 in actorhttp final()): at the program's end the fetch is in the *resolve* (aio pool job, opResolve,
takeRec 11) in flight: counts q1/q2 = started 5, ended 2 (open: get, client tm.next, resolve). abandonClients -> close -> group.cancel.
PoolWake.signal (aio.cone ~1635) calls takeBackDirect: it answers a pool job ONLY if still queued; "a job running is left" and answered
by its pool thread when it returns (directAnswer how=directDone, ~1800), which is outside any actor turn, so actors.waitQuiet and
hookBusy do not see it. Under load the thread returns late: aio final counts first -> resolve (1) + ClientActor stays alive (Fetcher's
HttpClient handle freed later) with its deadlineLoop `await tm.next()` (1) + the abandoned get (1) = 3. Seen once locally as q3 line
"started=5 ended=4" then 6/6 shortly after (after adding 100us sleep polling); normal runs 1. Not reproduced as a count of 3 locally
(0/80 with 1-core affinity and 4 parallel loops; gates were running so load loops were blocked). Mutants tried with no effect: sleeps in
resolveShared (cancel answers anyway), portEvents, udpAnswered, opSpent.
Fix idea: in aio, count direct pool jobs cancelled while running (PoolWake.signal non-grace branch when takeBackDirect false and
holdsOp true) until their directAnswer, and wait for that count (bounded 5 s) in final() with waitHookIdle, then waitQuiet again;
ALSO the ClientActor must be gone: after the resolve answer, dial resumes with closing -> returns; the Fetcher frame/HttpClient drop is
turn work so waitQuiet covers it. Race-free marking needs one atomic per record (reuse Ask.bounded for non-file jobs, set by CAS-less
store under holdsOp check; decrement only if set; accept the tiny race or use a new Ask field `lateCancel`, one constructor at aio.cone:787).
Proof needed: a mutant sleeping in the pool job (e.g. thread.sleep 100 ms at top of namecache.resolveShared: earlier mutant showed no
effect at count time only because the cancel took the job back while still queued; make the job *running* by sleeping long inside it and
having the cancel arrive meanwhile - it did not trigger: check that resolve of 127.0.0.1 even reaches resolveShared, maybe a literal
bypass elsewhere (iocore resolveWork) - sleep there instead). Then master-with-mutant 3 vs fixed 1.
Remaining after the fix: exitorfetch same check; Linux run of exitfetch (linuxq); whole aio/actors/actorhttp packages; PR; quality pass; result.json.
