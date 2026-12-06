# Row 861 handover (lane 3093 -> successor)
Read: brief (MyDrive\Incubator\Cone\Briefs\row-861.md, Part 2 and "Answered 30 Nov"), protocol, this note.
Worktree C:\src\cone-wt-1322, branch lane-1322-row861. Never push until finished; FULL gate is the session's. Report goes to Ruminations\row-861-build-report-<date>.md.
Lane 3091's note (merge details, judgement calls) is in `git show 2fbb6fc60:build/HANDOVER.md`; lane 1322's "New public names"/judgement calls: derive from `git diff origin/master...HEAD`.

## Done
- origin/master merged (de4c79725), compiler built, build\x64-release current.
- Packages all green: quic 6/6, http3 12/12, http2 23/23, httpconn 29/29, actorhttp 75/75 (+5 examples), httpclient 21/21, h3driver 37 (h3credit now passes, 25 checks; h3endpointflood failed once under two gates' load, ok alone). Helpers build\pk.ps1 <pkg> <tag>, build\one.ps1 <pkg> <tag> <test>.
- h3credit and h2credit: inOrder now has the server fill the newest response first (otherwise the mutant did not stall).
- Mutants: HTTP/3 credit gate off -> inOrder(20) 0 of 20 (plus 2 checks); HTTP/2 sendCredit unbounded -> inOrder(20) 0 of 20 (plus 1); HTTP/3 send share unbounded -> 5 checks fail, connection lost.
- Unread streams hold one smallest block (4 KiB, in QUIC) per stalled stream; test checks <= streams x 4096. Say so in the report.

## Suite result (arrived after the handover; replaces item 1 below)
build\suite-3093-e.log: 3071 runs, 3067 passed, 1 skipped, 3 failed, all program timeouts at 60 s beside gates: core_nullable_literal_first, closure_callable_owner_variance, enum_flow_closure_arg_local_view_accepted. All three pass alone (build\suite-three-3093-f.log, 4 of 4 runs). The suite is done at this head; rerun only after the next merge of master.
The rows.sh run started by 3093 may still have been waiting on the gate: check for a live one before starting it again.

## HTTP/3 load rows ran (rows.sh, finished; logs C:\src\zz-lanes\3093\{r6,one100,w200x100,w200x100b}.log): INVESTIGATE FIRST
Server stayed up, refused 0 in all four, but NO request was answered (responded 0): r6 204 of 204 failed "the peer reset the stream", connections closed 0; one100 100 of 100 reset and the 10 probe requests failed too; w200x100 failedConn 80, closed 105 (handshake timeouts); w200x100b closed 194 of 200. Cause not looked at: it may be the rewritten probe server (HttpResponse routes), the client, or a real bug in this branch. Not a pass. First try one request for /hello and /big against h3busysrv-def, and the same probe built from origin/master.

## Left
0. Before the PR: restore build/HANDOVER.md to master's (`git checkout origin/master -- build/HANDOVER.md`, or `git rm` if master has none); design chat ruled lane notes do not merge (see commit 164130df5). Keep a copy outside the repo first.
1. Suite: run build\suite.bat (vcvars, -j 8, long timeouts) through loaded-run -LrBuild, log build\suite-<N>-HHmm.log; takes 30+ min beside gates (run in background). The first run with default jobs had only 20 s compile timeouts in concurrency (load; that group passed with -j 2).
2. Load rows (not yet run; they wait for gates). Everything is ready in C:\src\zz-lanes\3093: `bash rows.sh` (HTTP/3: r6 51x4, 1x100, 200x100 twice) and `bash rows2.sh` (HTTP/2: same, plus h2big 200 conns large windows, socket unread). Server exes h3busysrv-def.exe (default count; maxHandshaking/perAddress 1100, no admit rate: temporary routedserver patch, reverted) and h3busysrv-c256.exe (also maxConnections 256), client h3busyroomy-x.exe. Logs <name>.log; PEAK line gives refused (iobuf.stats().refused, all refusals). Rebuild with bld.ps1 only if compiler/packages change (needs the examples re-added; sources zz-lanes\3093\h3busysrv.cone and zz-lane1120\h3busyroomy.cone with maxConnections 256). If refused > 0, name by site (needs temporary counters). Report margin (peak slab-rounding overhead per connection; heldBytes vs lentBytes helps) for r6 and 1x100. State plainly: HTTP/2's sum is not kept past about 128 stalled connections, nor across HTTP/2 and HTTP/3 in one pool; propose the follow-up row.
3. Timed rows owed (h3driver download and latbench vs master, H2 and H3 apart, plus small-initial-credit download): timed:true checkpoint with timed-request.json if a command can be named (Bug 130's bench is C:\src\zz-lane1122\bench\), else say owed.
4. Docs: quic.cone EVENTS comment (~line 78-125, Reset on a refusal), h3driver.cone CREDIT AND MEMORY (~line 292), http2.cone sendData/sendCredit comment (~line 347). Check first what is already written.
5. Merge origin/master, re-run touched packages, commit with trailer, push, `gh pr create --base master` (body ends with the Claude Code line; list new public names). result.json.

## Judgement calls (add to 3091's)
- In-order test order changed (newest first). Unread-hold check relaxed to a block a stream. Datagram-refused check dropped from h3credit (a 40-byte datagram needs no pool block, so the retry path is not provoked by that test: say it is untested there).
