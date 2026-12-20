# Row 1432 handover (lane 4871)
Worktree C:/src/cone-wt-1432, branch lane4871-skreached. 1426 merged (#2276): PR need not be draft.
DONE: scenarios collection_flow_shapekeeping_global_{xpkg,src} (test/cases/collection, cases.toml registered); master proof
build/master-proof-4871-c.log (src 1 pass; xpkg FAIL 0 diagnostics = the hole); fix in compiler/c/ir/shapeinfer.c
(skRecordedKey, skSayKey; used in skMethod and skDeathAsk after the reached[] loop); head proof build/head-proof-4871-a.log
(both pass); full suite on head build/suite-4871-head.log: 3068 scenarios, 3230 passed, 5 skipped, 0 failed (compiler built
with build/cone-build.bat via loaded-run -LrBuild; log build/build-4871-fix.log). Doc: compiler/c/doc/phases/flow.md paragraph.
Packages congo test started in background on head (log build/pkgs-4871-head.log): it was killed or unfinished at handover;
RERUN it (packages dir, env LIB += C:\libs\SDL3-3.4.16\lib\x64;C:\src\cone\deps\openssl;C:\src\cone\deps\ngtcp2; CONE_DEPS=C:\src\cone\deps)
and look for the expected new refusals (aio RoomWatch/PoolWake was fixed by row 1426; actorhttp users may now fail: list each).
LEFT: (1) packages run + list new refusals; (2) the mutant: make skRecordedKey return 0 at its top, rebuild, run the xpkg scenario
-> must FAIL (log it), then revert; (3) a mutant is a compiler edit, not committed; (4) step-3 report (below); (5) commit, merge
origin/master, PR (`gh pr create`), result.json (needs checks table, left []), quality-pass.md, final report.
Step 3 findings (scratch probes in build/probe, not committed):
- flow.c 2787/2889/2981 gate on 'var' (writable) globals (reshapeMutGlobalsReach). A valid library cannot have a writable global of a type that
  needs finalizing: plain 'var' is ErrorGlobalShare, '@threadlocal var' is Error 1182 (probe build/probe/q2.cone). From source a user's own call gets 1339
  there; no library include file can carry such a global, so no hole in valid programs. Records also do not say var vs let, so mirroring would
  over-refuse let Arc[Mutex] globals: a design choice if anyone wants it.
- flowpath.c 6014/6033/6107 enumerate reshapeGlobalAt types into INode* conts for loans from a virtual result; a library global's types are absent.
  Fixing needs pseudo-conts for keys (design choice). My one two-package probe (view from `&<Firster` held across q.poke(), build/probe/{src,inc}.conebuild
  with user2.cone) was accepted from source AND from the include file, so it shows no divergence; the sites are unproven either way.
Judgement calls: check by key (memo keys of what the method runs), not by pseudo-INode; messages differ from skSay ("runs a function of a package whose
include file records ..."); opaque memo flag ignored (otherwise every method running unread code would be refused).
