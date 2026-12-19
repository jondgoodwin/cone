# HANDOVER, row 1609 (lane 4823): [docs] spatialindex, groundcover, terraingen, gpuwork

Brief `Briefs\row-1481.md` (read it and `row-1457` pilot report first). Worktree `C:\src\cone-wt-4823`, branch `docs-1609`, commit 72ac24f25 (WIP).
Scratch `C:\src\zz-lane4823` (logs/, tools/, guide/, docs-*.txt, missing-*.json).

## How to run congo (loaded-run.ps1 refuses "nested 4 deep" from the lane shell, same as the pilot)
`cd packages/<p>; export CONEC=C:/src/cone/build/x64-release/conec.exe; python ../../tools/congo/congo.py doc` (and `... test`, `... run examples/x.cone`). Use the `-LrLane 4823` wrapper first; fall back to direct if refused, and say so in the report.
The bash hook blocks `sed -i` and `python -c` with open(...,'w'): edit with Edit/Write tools; run my scripts as files.

## Tools (C:\src\zz-lane4823\tools)
- `conv.py <abs pkgdir>`: needs a FRESH `build/doc/<pkg>.json` from `congo doc` on the unconverted files; turns the `//` block above, or the trailing `//`, of each undocumented pub item into `///`; writes `missing-<pkg>.json`. Run once only per state of the files (it uses the json's line numbers); `git checkout` the package first if run twice.
- `fix.py <abs pkgdir>`: capitalises first word and ends each `///` run with a period (skips runs with code fences).
- `apply.py <abs pkgdir> docs.txt`: docs.txt has `@ item.path` (as in the json `path`, e.g. `spatialindex.Bvh.len`) then doc lines; inserts them above the item. Needs a fresh json (run `congo doc` after conv/fix). See `docs-spatialindex.txt`.

## Done
- **spatialindex**: finished. `congo doc` 99 items, 0 missing, no warnings (logs/doc-after-spatialindex.log; before 0/99). Guide in `src/spatialindex.cone` (`//!`); its example is `guide/spatialindex.txt`, compiled and run OK (copy into `examples/zzguide.cone`, `congo run`, delete after). TODO: `congo test` in spatialindex (tests/*.cone) and a rerun of doc on the final head.
  Disagreement: the old header said a visitor is passed as `&mut visitor`; the code takes `&uni F`; guide follows the code.
- **terraingen**: mechanical conversion done and committed (conv + fix). Still missing 118 (list was printed: ErosionPlan*, ErosionResult fields, Heightfield fields and fns, NO_CELL, Level, Hydrology fields/maxAccum, RiverSpec.maxDepth/standard, TerrainSpec fields, Landscape + fields/methods, gridOf, buildLandscape, FAR, Biome fields/make/water/nearWater, MaskSpec, BiomeId.index, BiomeIds, MaskSet fields, GroundSignals fields, groundSignals, erosion.ErosionParams (+w,h), shape.MAX_LAYERS, Layer.octaves/off/fbm/ridged/billow, ShapeParams.seed/layers/warpOctaves/centerX/centerZ/flat, Grid fields). Write them into `docs-terraingen.txt` and `apply.py`. Get the exact list from a fresh `congo doc` json (items with visibility pub and empty doc).
  Also: write the `//!` guide from the `terraingen.cone` header (keep file list/"how" parts as `//`; the header example uses `alpine`, `buildLandscape`, `cutTile`, `groundSignals`: all exist; `buildLandscapeOn`, `generateGpu` are NOT in this package (terraingengpu) so the guide must not name them as here: a disagreement to report). Compile the guide example. A stray/misplaced `///` in `gpu/shape.cone` on `ShapeParams.detailAmplitude`: "The amplitudes' own range, 2 or 3 fills [0, 1]..." (it continues `contrast`, the real doc for detailAmplitude is the trailing comment "metres of fBm added after the shaping, so a terrace's flat is not glass"): fix and list. Secondary-file headers keep plain `//`.
  Before counts: 0/226.
- **gpuwork** (before 0/136; src has gpuwork.cone root + job, kernel, twin, works) and **groundcover** (before 0/220; renderer.cone is 10,320 lines: check it is mostly shader text/data) NOT started. Same recipe: `congo doc` (json) -> conv -> fix -> `congo doc` -> apply docs -> guide -> compile guide example -> `congo test`.
- No `lib-*.html` manual section exists for these four packages (grep found none): nothing to repoint.

## Left to prove (result.json `checks`, each with command and log)
doc for each of the four (after), guide example of each compiled, `congo test` for each (name any that cannot run), full test_congo left to the gate. Logs so far: `C:/src/zz-lane4823/logs/doc-before-*.log`.
Check: strip `//`-only lines from before and after and diff = empty (no code change); `git diff -U0 | grep '^[-+]' | grep -v '//'` should show only blank lines.
Final: merge origin/master, push, PR "(row 1609)", result.json with `left` for anything not done (add a row with `add-row.ps1` for packages not finished; see the brief's "When you can't finish").
Judgement call so far: a long `///` first paragraph is split after the first sentence and re-wrapped (conv.py).
