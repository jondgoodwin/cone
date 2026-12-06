# Lane 1641 / row 1176 HANDOVER (worktree C:\src\cone-wt-1641, branch lane-1641-row1176, base 86b41774d)
Nothing built or tested yet. Compiler/conestd untouched, so (if C:\src\cone HEAD == 86b41774d) copy conec/conestd/conestd-cone per protocol Setup 3, no build.

## Done (committed, unbuilt)
- packages/aio/src/aio.cone: deleted trait Hosted, HostJob, HostReplyJob, HostHead/HostBlock, Host[S], host[S], newHostBlock/hostMake/Turn/Complete/WakeAt/End, attachHost, takeFresh, takeHostJobs, offerAll, serveHosts, turnHosts, endAllHosts, endHost, removeHost, newHostJob, AwaitJob + newHostAwaitJob/startHostJob/runHostAwaitJob/dropAwaitJob/dropStartedAwaitJob, runHostJob, jobBlock (folded into newJob), nullHost, JobHead.host, run's `at` param (now run(job, lp)), IoThread fields fhead/ftail/hosts/until, ioMain's offerAll/takeFresh/takeHostJobs/endAllHosts/serveHosts/turnHosts and the "no stand-aside with hosts" test; enqueue's host branch; quickPass's fhead test. waitTo is now forever(). dropJobAt kept (aio's own use it). Header comments rewritten (HOSTED SERVICES paragraph replaced by a short NO HOSTED SERVICES note).
- git rm: aio tests bug69mixedlater, hosted, hostending, hostshareable, seamdrop, seamhollow, seamlater (the seven); and suite cases test/cases/concurrency/concurrency_aio_host_reply_refused.cone and _wrong_service.cone with their cases.toml entries (they used aio.host; not named in the brief, forced by the deletion).
- h3driver src comments (h3driver.cone, driver.cone) no longer say hosted/aio.Hosted.

## Users found by grep (Host[/host[/jobs/ioMain host turns)
- aio tests (7 above) -> deleted. 2 suite cases -> deleted.
- h3driver/tests/hosted.cone (line ~554 `host: Host[Svc]`, `aio.host[Svc](&makeSvc)`) -> TO DO: rewrite (see below).
- No other package uses Host/host (actorhttp, httpconn, httpclient: none; only comments).
- Generic compiler tests (test/cases/generic/*, meta_layout_reject_chain) declare their OWN Host/Hosted: not aio's, leave.
- Docs mentioning it: compiler/c/doc/nodes/generic.md:1132, compiler/c/doc/phases/type-check.md:972 (use `Host[Svc]`/Hosted as example names: check whether they cite aio; reword to say a user-declared generic), packages/actors/src/actors.cone:4420 (comment "aio package makes the envelope of a hosted job's reply"), kinds.toml 33 "HostJob" label comment in aio.cone ~line 771 (MEMSTATS kind 33 now = aio's jobs; left). Still to grep: doc/design/*.md and packages/aio/README or doc for "hosted"/"Host".

## To do
1. Rewrite packages/h3driver/tests/hosted.cone (554+ lines; read its Svc and what it checks) into a test calling Driver's turn/complete/wakeAt/end directly on a Loop (no aio.host): same checks, driven by a hand loop (poll lp, complete each, turn). Rename file e.g. driven.cone if the test list names it (check h3driver tests dir/congo.toml). Add a mutant: copy that ignores wakeAt (loop waits with a fixed/forever timeout instead of wakeAt) and show the test FAILS on it (build mutant in a scratch folder under build\, not committed, or an env/flag-free second test file not committed). Report that it fails.
2. Fix docs listed above.
3. Build (loaded-run.ps1 -LrBuild -LrLane 1641; set LIB with SDL3, C:\src\cone\deps\openssl, C:\src\cone\deps\ngtcp2; CONE_DEPS=C:\src\cone\deps): `congo test` in packages\aio (baseline count first from origin/master worktree or C:\src\cone build), packages\h3driver, then dependents of aio/h3driver (grep imports: actorhttp, httpconn, httpclient, quic?, etc.; tests/examples). aio tests: expect baseline minus 7. Run test/run.py group concurrency (suite minus 2 cases). Gate FULL: aio is not in the "full" reach list literally, but brief says FULL: run suite + packages touched + dependents; the rest is the session's.
4. Commit, report. No push. Quiet window from 00:55 EST: no build/test after that.
## Judgement calls
- Deleted trait Hosted/HostJob/HostReplyJob too (only users were Host and h3driver comments).
- Removed JobHead.host and run's `at` param (dead without hosts).
- Deleted the 2 suite reject cases that used aio.host.
