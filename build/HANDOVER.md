# Handover row 818 (lane 3428)
Worktree C:\src\cone-wt-3383, branch lane-3383-embed, head = see git log. Compiler, Congo (py+Cone), tests, docs are all committed.
Done: test_congo embed test expectation fixed (app also reads the embed). Nothing else verified.
Problem: `python test/run.py meta_embed_run meta_embed_reject_parse meta_embed_reject_utf8` is intermittently hung/very slow on this machine
(a gate gate-test.ps1 pid 32636 ran 17:43 8 Dec onward; file reads took 6s). One run finished in 3.2s: --bless REFUSED meta_embed_run:
"exit status 1 (ExitError), expects 0" => the run test program fails to compile or run. Log: build\meta-3428b.log.
Next: compile/run test/cases/meta/meta_embed_run.cone via run.py (no --bless) to see the compiler error; fix; bless (check .out by hand vs the files);
UTF-8 mutant (skip utf8BadOffset check in literal.c slitCoerce); test_congo embed test with and without CONGO_EXE (build Cone Congo first);
full suite, test_congo.py; merge origin/master (was 0 behind); PR (reach: everything). Judgement calls: see lane-3383 HANDOVER.md.
