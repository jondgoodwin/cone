# HANDOVER lane 4082 (successor of 4079), row 1292 (brief row-1284.md; &mut->&uni src sweep of 27 runtime/utility pkgs)
Worktree C:/src/cone-wt-4079, branch lane4079-uni-rt, base e25d2e9c3. Read lane-4079.md handover (method, tools in C:/src/zz-uni) first; this adds:

## Done this lane
- All 27 packages + all 149 packages that import them BUILD clean (b4082-all.out was run before the last few reverts; reverts only loosen, but rebuild a sample).
- Rule-5 reverts to `&mut` (callers outside the row hold &mut): all `pub fn` of iobuf and streams (script C:/src/zz-uni/l4082-pub.py), streams private fns too (drain, lengthPrefixed), sync Receiver/OneshotReceiver (lines ~2066-2470, 2544-2670; `final` stays &uni), LatestWriter.put, readNewer out, random osFill/next/unit, the `<-` operators (all pkgs, l4082-ops.py), actors gc alloc/allocImm/allocate/pushFinal/blockNew/Grow/Give (compiler `new self`), aio openWork/resolveShared (iocore WorkFn), actors answerTo/answered/post. makeActor dispatch + regionOf stay master's `&uni`.
- Lesson: generic code only errors when instantiated, so BUILD errors miss things; `congo test` finds them (operators `<-`, `new self`, callbacks `&fn(w: &uni Writer)`).

## Test status (log z4082t-<pkg>.log in C:/src/zz-uni; read the "Result" line; t4082-1.out has a grep artefact "failed:")
passed: stages 12/12, iobuf 24/24, bufpool 10/10, thread 10/10, time 4/4, streams 19/19 (after fixes), actors gc tests 15/15 (full actors run must be redone on head), aio 98/100 earlier (poolhere passes on rerun; readany "after its time" 70-400ms timing check fails twice on head but passes on master z4082m-ra.log: rerun on a quiet machine, else investigate).
fixed but NOT retested: sync (channelspsc, channelboundedstress: `<-` now &mut), trace (9 tests + example logcost: `<-` overloads now &mut).
still to run: remaining of the t4082-1.out sequence (actortrace ioerror cancelgroups path fs posix libc stdio url random closurelib collector rcweak arena slots timewheel conestd) -- rerun everything on the final head: `pwsh -NoProfile -File C:/src/zz-cone-module-tools/loaded-run.ps1 -LrBuild -LrLane <N> bash C:/src/zz-uni/l4082-t.sh <pkgs>` (it prints grep of 'passed|failed', read "Result" in logs).

## Next
1. Fix any test failures (typically a revert to &mut of the callee named by the error; baseline failures on master with `bash b.sh cone <pkg> <log> test <name>`).
2. Dependents' tests: iocore http1 http2 http3 httpconn actorhttp quic tls httpclient deflate netmsg stageio archivestage tarfile audiomixer llmrun logsink process pool pools (build was clean).
3. Log: `git grep -n '&mut' -- packages/<pkg>/src` for the 27 -> C:/src/zz-uni/l4082-left.txt (format pkg:file:line: text, see how it was made: git grep | sed 's#packages/##; s#/src/#:#'), `python C:/src/zz-uni/l4082-log.py` -> l4082-log.txt (adds package|file:line|pattern|why, ~294 lines), then APPEND (>>) it to C:/Users/jondg/MyDrive/Incubator/Cone/Ruminations/shared-mutable-left.md. Check classification quickly (aio `shared: struct field` 28 lines; others gap:).
4. PR: merge origin/master, counts before/after (&mut master: actors 194 aio 89 stages 29 streams 77 iobuf 29 bufpool 9 sync 40 thread 8 time 5 trace 45 actortrace 8 cancelgroups 10 path 1 fs 25 posix 17 url 16 random 34 closurelib 2 collector 2 rcweak 4 arena 30 timewheel 30; now: git grep -c), note conv.py also rewrote &mut in doc comments, evidence table, result.json outcome pr.
