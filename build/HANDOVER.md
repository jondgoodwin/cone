# HANDOVER row W549 (lane 5669 -> next), worktree C:\src\cone-wt-5661, branch lane-5661-recipes, base origin/master 8ed4c016e

Design: C:\src\zz-lane-checkpoints\row-W549-design.md. Brief: Sessions\brief-surfaces-p3-pattern-recipes-and-cache-2026-12-22.md.

## Done (all in the branch head)
- Compiles; `congo test` in packages\surfacepatterns: 4 tests passed, 4 examples built (log build\head-surfacepatterns-5669-a.log). tests/recipes.cone + recipes.out: 129 checks (counted by hand: 21+21+14+14+4 keys... = 129), colour+normal pins agree with tests/patterns.cone (brick seed 9). Log build\head-recipes-5669-j.log.
- Prove-first on master: build\prove-5669-master.log (108 errors: Recipe not declared) from detached worktree C:\src\cone-wt-5669-master (can be removed: `git worktree remove --force C:\src\cone-wt-5669-master`).
- Mutant: planks.cone `cavity = 0.35` -> `0.36` (reverted): version test fails on decking ORM, log build\mutant-5669-cavity.log.
- Header of surfacepatterns.cone updated (file list, RECIPES AND THE CACHE / version rule). Example examples/recipecost.cone written.
- Timing (examples/recipecost.cone, run through loaded-run -LrCores 2, NOT quiet; machine was shared, the turnstile showed ~6 other lanes holding 20 cores around it; log build\recipecost-5669-a.log). ms: bakeRecipe / first loadOrBake (bake+store) / load; file 2.36 MB at 512, 9.44 MB at 1024:
  512: siding 139.9/45.6/3.15 (first call to bake includes warm-up), decking 40.2/43.8/2.62, cedar 38.7/42.3/3.34, garden 71.0/85.1/3.05, granite 98.0/101.6/3.07, fieldstone 61.2/73.3/2.57, redmaple 59.6/62.8/2.77, whitepine 53.4/63.5/2.55, pine 58.7/63.1/3.52, brick 30.1/38.1/3.22.
  1024: siding 165.0/197.2/13.39 (12.3x), decking 153.5/195.7/11.24 (13.7x), cedar 165.3/180.2/13.23, garden 260.1/272.0/11.56 (22.5x), granite 371.3/389.8/11.09, fieldstone 271.8/270.5/12.00, redmaple 233.9/250.5/12.30, whitepine 231.9/254.3/11.97, pine 237.9/246.5/11.89, brick 145.7/150.4/12.53.
  Every row printed `ok` (loaded maps hash-equal). Brief's "if falls short" clause: plank (siding 12.3x, decking 13.7x) is under 20x at 1024; flagstone (22.5x) is over. REPORT which part dominates: the load cost is ~11-13 ms at 9.4 MB, flat across patterns, so it is read+checksum+decode, not the pattern; planks are just cheap to bake (165 ms). Not yet attributed among disk/checksum/decode: optional quick split = time `fs.readFile` of the file and a word-wise FNV pass over it in the example (cacheSum is private in bakecache.cone; load path = readFile, cacheSum, memcpy into new maps, bakecache.cone:187-200). Mergeable anyway (files are read, not rebaked).

## Still to do
1. (optional, <=2 rounds) attribute the load time as above; else say "not split".
2. Build the other importer: `build\runcmd.ps1 packages\weberpenn <log> "build"` or congo test conifers per brief: use `pwsh -NoProfile -File build\runcmd.ps1 packages/weberpenn conifers-5669.log "run --release --example conifers"` is NOT wanted (do not run windows); use `"build"`/`"test"` of weberpenn so conifers.cone builds (examples are built by `congo test`). Save the log, result in checks.
3. `pwsh -NoProfile -File C:\src\factory\tools\names-check.ps1 C:\src\cone-wt-5661` and fix flagged names (new public names: Recipe, recipeSize, bakeRecipe, MAX_RECIPE_SIZE, PatternCacheLog, cacheKey, cacheFileName, defaultCacheFolder, loadOrMake, loadOrBake, trimCache, MAX_CACHE_BYTES, CACHE_FORMAT?, PATTERN_VERSION, KeyHash is private).
4. Quality pass (C:\Users\jondg\.claude\scripts\quality-pass.md); `///` on every pub item (check trimCache, cacheKey, CACHE_FORMAT, MAX_CACHE_BYTES); git status --ignored (tests/recipes.out must be committed).
5. Merge origin/master, rerun `congo test` in surfacepatterns (build\runtest.ps1 "" <log>: params Test, Log), commit with `Co-Authored-By: Claude Sonnet 5.5 <noreply@anthropic.com>`, push, `gh pr create --base master` (body ends with the Claude Code line, lists judgement calls, Shared mutable: none (`&uni` only), public names).
6. result.json (outcome pr, checks table: acceptance 1,2,2b,3 = recipes test on head; 4 version test + mutant log + prove-first log on master; 5 congo test + conifers; 6 header; 7 timing from recipecost log; left: []).

## Helper scripts (worktree build\, git-ignored): runtest.ps1 (param Test Log [Wt] [Pkg]; env EXTRA appended, e.g. --bless), runcmd.ps1 (param Dir Log "<congo words>"). Bash cannot `sed -i` (hook): use Edit.

## Judgement calls so far
- loadOrMake drops the brief's `texelsPerMetre` (the key stands for all inputs); takes `log: &uni PatternCacheLog` (no global) and `make: &uni F` (a closure that counts calls changes its state, so `&F` is refused: Error 1397).
- `bakeRecipe` returns a pair `(TextureSet, asked size)` (brief step 1 vs 2 disagree; pair follows step 2). `recipeSize` returns (asked, used).
- PatternCacheLog has no field defaults (a String default is not a constant: Error 1015), so `PatternCacheLog.make()`.
- Default cache folder has a `recipes` subfolder (the island's prune deletes foreign day-old files in its folder). Files `.pat`; cap trims only `.pat`, keeps the file just written, oldest by write time.
- `cacheKey(recipeKey, size, version)` and `cacheFileName` are public (the test shows the version enters the key).
- Key struct `KeyHash` (private, FNV-1a, floats by .bits()); `rcMixFloats[N]` generic was refused (Error 1013), hence the struct.
- Version-test pins at 64 texels for 10 presets (siding 1, decking 2, cedar 3, garden 4, granite 5, fieldstone 6, red maple 7, white pine 9, pine 8, brick 9).
- Mutant changed decking only (siding has gap 0, so the planks constant is not seen in siding's maps).
