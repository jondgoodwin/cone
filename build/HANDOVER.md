# Lane 3338 (successor of 3329), row 1293. Brief: Incubator\Cone\Briefs\row-1284.md. Read lane-3329.md too (tips).
Worktree C:\src\cone-wt-3329, branch lane-3329-uni-src-coll (merged origin/master 9b75a7036; no compiler change), head 613b6080c, pushed.
Scripts C:\src\zz-lane3329: run.sh <pkg> [secs] (build + rev.py loop; handles 1056/1064, multi-package), back.py (re-&mut lines), fwd.py, b.sh, test5.sh.
rev.py can over-revert other row packages by method name: check `git status` after each loop.

Done: garmentdrape example fixed (8/8 + ex; hybrid timed out once under load, passed alone).
Done (src converted, builds clean): actorhttp (382 &mut -> 263 code &mut left, before the h3 revert), httpclient (297 -> ~162).
 h3driver src, httpclient/src/h3.cone and actorhttp/tests/h3endpointfake.cone are BACK TO MASTER: H3Server/H3Client implement both httpconn.ServerProto/ClientProto and
 httpclient.H3*Conn, so convert httpconn first, then those traits, h3.cone, h3driver and actorhttp/src/h3adapt.cone together.
 HttpRequestBody all/pieces/drain stay &mut (gap: public API, tests/routedbegun.cone:83 holds `var req`).
Tests: before the h3 revert, actorhttp 77/78 (routedbegun then fixed and passed alone; answerfirst failed once in actorhttp-test-114821.log, passed next full run), httpclient 21/21.
 After the h3 revert, all under gate-train load (1h run, killed at limit): h3driver 33/40 (h3driver-test-123132.log: blockbudget h3endpointflood h3endpointretry listenerbusy resgenh3 responderh3 uploadwalk),
 httpclient 20/21 (order: a timing bound), actorhttp partial (actorhttp-test-131239.log: hostilewrite keptalivealloc lazyrec lentreuse listenretry manual poolpressure poolpressureh2 race ...).
 THESE ARE UNEXPLAINED: next step = re-run them alone, and on master (C:\src\cone) if they still fail; a real one means a permission edit in actorhttp/httpclient changed behaviour.
Then LEFT: httpconn(380) http3 http1 http2 quic tls sse netmsg http h3driver; renderxr render gpuwork gpu pool pools iocore.
Not yet logged to shared-mutable-left.md: actorhttp httpclient (the loop over-reverts: retry survivors by hand and check each for a second holder; log.py why() is rigiddynamics-specific).
Reach/PR notes as in lane-3329.md. Large row: splitting into PRs along packages is allowed by the brief (e.g. PR now for llmreference voiceaudio rigiddynamics garmentdrape humanbody).
