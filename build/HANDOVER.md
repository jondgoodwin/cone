# Handover, lane 4358 (row 1471)
Head 5cf93eee1 on lane4358-io-op-path: item 1 partial only (shared.cone hasLimit skips dueOutcome; 4 duplicate dequeued clock reads removed after stampIssued).
Items 2 (try nonblocking read before takeRec; aio.cone readBufIn/takeRec ~743, 2951: needs the awaitable to be answerable without a record, deep), 3 (record.cone OpPool.fill in place), 4 (reused cancel group/held cancels) NOT done.
Tests: iocore 64/65 (groups 'promptly' flaked under load, passes alone). aio: closecompletion fails on master too (flake). Batch build/runpk.ps1 (aio, netmsg, http, actorhttp; logs build/<pkg>-4358-a.log) was still running slowly; machine very slow (git worktree add ~25 min).
Compiler copied from C:\src\cone build (no compiler change). No timed benchmark run.
Judgement: dequeued is now the issue-time clock read (before the syscall), not after it: sub-microsecond to microsecond difference.
