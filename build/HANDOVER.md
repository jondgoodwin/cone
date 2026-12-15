# HANDOVER row 1555 part B, lane 4623
Worktree C:\src\cone-wt-4623, branch lane4623-uni-b, base 244093494 (master). Compiler copied from C:\src\cone (same base; no compiler change).
Scratch/tools: C:\src\zz-lane4623-s (run python tools from the PowerShell tool, NOT bash: bash nests loaded-run; shell-inline python/sed that write files are blocked by a hook, use Write tool scripts).
- uniloop2.py <tag> <targets.json> <pkgcsv>: converts every fn param `x: &mut T` (not `&mut Array`, not in `&fn(` types) in the 10 stream pkgs to `&uni` (targets from mk.py), runs congo check (check.ps1 via loaded-run -LrBuild), reverts the function an error blames (callee at col, else enclosing), rewrites `&mut x` call args on an erroring line to `&uni x` (fixes). ~1 min/round, 13 rounds. Reverted list with reasons: reverted-b1.txt (211 lines; includes `fixsite` lines). Digester.feed (streams.cone:165) is skipped on purpose: cryptohash implements Digester by name = part C.
- Result so far (commit above = HEAD): 124 fns converted incl. Transform feed/pull/finish (finish fixed by hand with fixfin.py), 24 files. Hand fix: zstd fse.cone `buildKind` back to `&mut` (FseTable `is Default`: converting it gives Error 1013 at `init:1:1`, found by hunk bisect bis2.ps1/hunks.py).
## NOT DONE / next
1. Run check of that head for iobuf,streams,deflate,zstd,brotli,zipfile,stageio,archivestage,stages,tarfile,cryptohash (check.ps1, expect all exit 0; last full run before buildKind fix had only the 3 init errors).
2. Pass 2: python mk.py t-b2.json packages/iobuf ... (regen targets from tree; no reset), run uniloop2 again (functions whose callers converted may now succeed). Repeat until no growth.
3. Dependents: run check for the full pkgs.txt set (33 pkgs + cryptohash; ~50 min; baseline on master base.log all exit 0 except voiceaudio not finished) and loop the same way on dependents (callers may need `&mut x`->`&uni x`; fixes done by the tool). Transform trait callers in gltfimport imagedecode keyframetracks h3driver actorhttp httpclient http1/2 tls etc. pegasus3d check against head (C:\src path? find via part A's peg.log in zz-lane4613-s).
4. congo test of touched pkgs (test.ps1), a test failing: run alone on head and master. Commit everything incl tests/examples.
5. Log for each line that stays &mut: reverted-b1.txt + "second holder" notes (mostly "one holder, waits on <signature>"). Put in report/PR.
6. Quality pass (quality-pass.md), PR, result.json with checks table.
No prove-first test applies (spelling change only; the check on master = base.log).
