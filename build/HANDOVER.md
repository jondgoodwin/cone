# HANDOVER row W549, lane 5661 (worktree C:\src\cone-wt-5661, branch lane-5661-recipes, base origin/master 8ed4c016e)

Design: C:\src\zz-lane-checkpoints\row-W549-design.md (fresh-agent check done; its notes: tests/example/conifers check are acceptance items, add `///` on every pub item; trimmed: no RecipeSize struct (tuple), no clamped counter).

## Written, NEVER COMPILED yet (expect compile errors to fix)
- packages/surfacepatterns/src/recipe.cone: `pub enum Recipe` (Plank, Shingle, Flagstone, Rock, EdgingStone, Bark, Brick; `key()`, `tileMetres()` methods taking `self: Recipe`), `recipeSize(tileMetres, tpm) i32, i32` (asked, used), `bakeRecipe(r: &Recipe, tpm) TextureSet, i32` (set, asked), MAX_RECIPE_SIZE. Private helpers rcMix*. Uncertain: `self: Recipe` vs `&Recipe` when called as `r.key()` on a `&Recipe`; `match *r`; `Array[f32, N]` generic `rcMixFloats[N]`; `.bits()` on f32.
- packages/surfacepatterns/src/bakecache.cone: PatternCacheLog (loaded, baked, loadMs, bakeMs, note), cacheKey, cacheFileName, defaultCacheFolder (adds `recipes` subfolder), loadOrMake[F: fn() TextureSet](key, folder, log: &uni, make: &F), loadOrBake(r, tpm, folder, log), trimCache(folder, maxBytes, keep) with alias CacheFiles, MAX_CACHE_BYTES. Copied the island's file format (header 36 bytes), no SDL (time.Instant). Needs `.pat` files only.
- surfacepatterns.cone: appended `import fs; import path use Path as BPath; import time;` and `pub const PATTERN_VERSION = 1u32;` (MOVE the imports above the const / keep with the other imports, fine either way). STILL TO DO: update the header's file list (recipe.cone, bakecache.cone, PATTERN_VERSION rule).
- tests/recipes.cone: written (all acceptance 1, 2, 2b, 3, cap, version). The version test's `pinned(...)` calls have placeholder 0u64 hashes: run once, copy the printed hashes in (colour, normal, orm per preset; the colour/normal hashes of siding seed 1, decking 2, cedar 3, garden 4, granite 5, fieldstone 6, red maple 7, pine 8, brick: compare with the pins in tests/patterns.cone which use the same seeds at 64 as a sanity check (brick there is seed ? check; I used seed 10 for brick and 9 for whitePine: change brick to the patterns.cone seed to cross-check). Then write tests/recipes.out ("N checks passed" format like patterns.out: run and bless via `congo test recipes --bless`, after checking the count by hand).

## Environment
- Compiler copied into worktree build\x64-release from official 8ed4c016e (equal to merge-base). Run: in packages\surfacepatterns, `$env:CONE_DEPS="C:\src\cone\deps"; pwsh -NoProfile -File C:\src\factory\tools\loaded-run.ps1 -LrBuild -LrLane 5661 -LrCores 2 python ..\..\tools\congo\congo.py test recipes` (a `test <name>` filter works). Machine was busy: the turnstile queue had 10 waiting; a prove-first run was queued (build\prove-5661-master.log, 113 bytes: only "waiting"). Prove-first on master is: the test cannot compile (no Recipe) - get that log once (run the test on a clean origin/master worktree or just keep the log above if it ended with a compile error; otherwise re-run before the src files are added, e.g. `git stash`-free: copy tests/recipes.cone into a scratch checkout of master).
- Never use a python write-open in a shell command (hook blocks it): use Edit/Write.

## Still to do
1. Compile and fix src + test; fill the pins; bless recipes.out.
2. Prove-first log (test fails on master), mutant: change a pattern constant (e.g. `0.35` cavity in planks.cone) -> version test fails; save log; revert.
3. `congo test` in packages\surfacepatterns (all pass) and build weberpenn\examples\conifers.cone (`congo test conifers`/build in packages\weberpenn).
4. Timing (acceptance 5/7, in the hand-in): small example packages\surfacepatterns\examples\recipecost.cone printing ms to bake each of the 10 presets at 512 and 1024 and ms to load from cache (loadOrBake twice into a temp folder; log.bakeMs/loadMs). Not a quiet timed run needed (ratios >> 2x): run through loaded-run -LrCores 2, report CPU load. If second build < 20x faster at 1024 for plank and flagstone: report which part dominates.
5. Header of surfacepatterns.cone; `///` docs on all pub items (struct fields of PatternCacheLog done; Recipe cases done); names-check `C:\src\factory\tools\names-check.ps1 C:\src\cone-wt-5661`.
6. Quality pass (quality-pass.md), merge origin/master, commit with `Co-Authored-By: Claude Sonnet 5.5 <noreply@anthropic.com>`, push, `gh pr create --base master` (body ends with the Claude Code line). result.json (outcome pr, checks table, left: []).

## Judgement calls so far
- loadOrMake drops the brief's `texelsPerMetre` (the key stands for all inputs) and takes `log` (no global); loadOrBake takes `log` too.
- `bakeRecipe` returns a pair `(TextureSet, asked size)`; brief's step 1 and 2 disagree on this, the pair follows step 2.
- Default cache folder has a `recipes` subfolder because the island's prune deletes foreign files a day old in its folder.
- `cacheKey(recipeKey, size, version)` is public so the test can show the version enters the key; files named hex(key+format).pat.
- Hash of `Recipe.key()` includes `size` (brief: every field); loadOrBake keys on the used size from recipeSize.
