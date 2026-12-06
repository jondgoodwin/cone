# Lane 3032 / row 1014 HANDOVER (worktree C:\src\cone-wt-3029, branch lane3029-row1014, base 131e03ad1)
## Done (all in compiler/c/ir/flowpath.c, flowloan.c/.h; debug prints removed)
- Hole 1 (owner via &mut): pwShapeStore exemption `frozen && SamePlace` now `&& !loanShapeIsCaller(loan)` (new accessor in flowloan.c/.h). Root cause: the marked loan is the LoanCaller loan of param h.
- Hole 2 (&mut Array[T]): ArrayRefTag accepted in pwLentArg (container = element type), pwLentByName, pwLendRef.
- Hole 3 (cap 8): lentpl/lentloan/lentcnt/storing/lentstored are per-arg tables (local[8] / memAllocBlk when nargs>8); `i >= 8` removed; pwOwnLoans bound check.
- All four probes C:\src\zz-lane3029\p\zz1241_h_* (+ q_ownparam, p_recv, p_ref, s_arrref) refused 1426 with build\x64-dev conec; good orders accepted.
- Tests added: test/cases/collection/collection_flow_view_owner_array_arg.cone (6 `//~ ErrorShapeStore`, verified by --check) and collection_view_owner_array_arg_success.cone + .out (the .out is a PLACEHOLDER "2\n" x4: check what run.py produces, expected "2.0"-style per printFloat; verify by hand against source: each prints the first pad value 2, then stores).
- Docs: compiler/c/doc/phases/flow.md updated (lines ~2962, ~2992). Step-0 report written: Ruminations\row-1014-step0-report-2026-12-05.md.
- Release conec (build\x64-release) rebuilt with the fix. Baseline suite not recordable (first attempt failed stale-binary); compare any failure against master (C:\src\cone's conec).
- two_callee_push / holder_val (read2 report): my versions refused already on master; not reproduced. Say so in the PR.

## Left
1. Suite: a run was started in background -> build\suite-3032-after-*.log (started ~22:00; it may have been killed when the lane ended; if the log has no summary, rerun `python test/run.py` via loaded-run.ps1 -LrBuild -LrLane N, background, timeout 3600000). Fix .out via check/`--bless` only after hand verification. Run `python test/run.py --coverage`/codes if the suite asks (new test names).
2. test_congo.py, the Cone Congo (python congo.py build in tools\congo, CONGO_EXE test), package run (`congo test` in packages with SDL3/openssl/ngtcp2 LIB, CONE_DEPS) -- compiler change => everything; the session runs the long parts, but run at least a `--check` sweep of packages for newly refused code.
3. ASan 10/10 on the Linux server for the 4 zz1241_h_* probes, master vs fixed (C:\src\zz-lane1241\asan\asan.sh adapted; needs pushed branch; linuxlock.sh take/release). Optional if time: master refuses nothing of these.
4. Merge origin/master, `git status --ignored test/`, commit, push, gh pr create (body ends with the Claude Code line), report.
## Judgement calls
Cap lifted rather than refusing past 8; caller loans no longer exempt from the shape-store check (affects every shape loan reached through a &mut parameter: watch the package sweep for newly refused code); array-ref container = element type.
