# HANDOVER lane 3046 (row 1223)
Worktree C:\src\cone-wt-fuse3046, branch lane3046-inline-stage, base 131e03ad1. Compiler copied into build\x64-release (same as master at base).
Scripts (mine, outside repo): C:\src\zz-lane3046\t.ps1 (-Test <name> -Extra "--bless"; one test), pk.ps1 <pkg> (whole `congo test` in a package, log in build\pkg-<pkg>-3046-<HHmm>.log), b5run.ps1 <piece> <stages> <cores> <mode> <ahead> (B5 harness against the worktree).
## Done
- packages/stages/src/piecegen.cone: ahead(g,0) returns g; transformed/digested at 0 therefore inline (no code change there, comments); header paragraph "A STAGE THAT RUNS WHERE IT IS WALKED"; MUT_INLINE_FRESH_BUF mutant in walkTransform. Committed (59f66e3d6).
- tests/piecegeninline.cone + .out (49 checks): A mixes 0/2,0/0,2/0,2/2 same bytes+digest; B buffer-count (150 pieces: 39 takes; mutant 189) via iobuf.stats().takes; C drop; D walker death; E deadline cut -> Err holds Cancelled; F out of memory (300 chains). Passed 5/5 at the end. Earlier 180s timeouts were F too slow in debug (20 pieces/chain); now 4 pieces.
- Mutant verified: `congo test piecegeninline --no-cache -DMUT_INLINE_FRESH_BUF` (flag is -D<NAME> joined) fails B.
- Existing piecegenstop C ("no run-ahead", n=0) still passes, now inline (no message-count test changed; nothing in repo passed 0 before).
- `congo test` in packages/stages: 43 passed, 0 failed, 6 examples built (log build\pkg-stages-3046-*.log).
- Names page appended: Ruminations\public-names-2026-12-01.md (new section for row 1223).
## Left
1. `pk.ps1` for stageio, archivestage, httpdecode, actorhttp (and h3driver imports stages: digested/ahead). Report failures by test name. Also python test/run.py --build suite (log build\suite-3046-<HHmm>.log) and compare to master baseline (not recorded yet).
2. Step 4 untimed B5 direction: `pwsh -NoProfile -File C:\src\zz-lane3046\b5run.ps1 1024 4 1 a 0` and `... 64 4 1 a 0` (and `a 2` for comparison, `g 2` for the in-actor column); B5 refs: sweep.csv in C:\src\zz-bets-B5 (cone,64,4,1,997 = g mode). Report what it shows; use loaded-run.ps1 -LrBuild? it is untimed so run via pwsh normally but mention load.
3. Timed-window script for the report (step 5): B5 one.ps1 sweep at ahead 2 and 0 (C:\src\zz-bets-B5\sweep.ps1 / one.ps1 take Mode and Ahead args), plus the 100-stream hash/deflate rows and socket row at 2/2, 0/2, 0/0 and small-streams row, messages per piece: write script into C:\src\zz-lane3046\ or the repo and give its command. (Not run in this lane.)
4. git fetch, merge origin/master, push, gh pr create --base master (body ends with the Generated-with line); result.json outcome "pr".
## Judgement calls so far
- `ahead(g, 0)` returns g itself (brief: "ahead and the stage functions take the n==0 branch").
- digested n=0 inline: its Teller/DigestBox unchanged; the Future still answers via DigestBox.
- Test F pressure uses plain `noise` source buffers + inline Deflater; fails counted not printed (nondeterministic).
- No .exit file kept for the test (blessed only after a passing run).
