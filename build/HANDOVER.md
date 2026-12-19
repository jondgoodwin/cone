# HANDOVER, row 1574 (lane 4809), worktree C:\src\cone-wt-4809, branch docs-1574 (from origin/master ac84d6c36)

## Done and committed (congo doc: 0 public items without a doc; guide example copied out and run OK)
terrainlod, gpusample, vector2dgpu, terraingengpu, richtextgpu, diagramlayoutgpu, msdftextgpu, sdfmeshgpu
(sdfmeshgpu includes gpu/gridnet.cone). "Before" counts: terrainlod 60 missing (0 docs); the others had 0 `///`
(gpusample 24, vector2dgpu 9, terraingengpu 3, richtextgpu 19, diagramlayoutgpu 27, msdftextgpu 31, sdfmeshgpu 18+16=34).
Logs: C:/src/zz-lanes/4809/logs (doc-<pkg>.log, guide-<pkg>.log); terrainlod: C:/src/zz-lanes/4809/doc-terrainlod.log
(its guide run was done by hand, not in logs: re-run check.sh terrainlod to get logs).

## Left (not started): analyticdaylight, pbrmaterial, oceanwaves, oceanwavesgpu, terraingen (has gpu/ folder: erosion.cone,
shape.cone, more public items than src/ shows), garmentdrapegpu, gpupart (0 pub items; only main.cone, check what congo doc says),
spatialindex (99 pub), groundcover (220), vfx, gpuwork (132), autolodgpu, terrainlodgpu.
gpu/ folders are NOT counted by `wc src/`: terraingen, gpupart, sdfmeshgpu have one; check each package for gpu/.

## Tools (C:/src/zz-lanes/4809/tools)
- adddocs.py spec.txt (run from worktree root): `@@FILE path`, `@@HEAD n` replaces first n lines (the root's header comment) with the
  //! guide text lines (write them with the `//!` prefix yourself), `@@[-][~] prefix` inserts `///` lines above the next line starting with
  prefix; `-` removes the // comment block directly above, `~` strips a trailing // comment. See spec-*.txt in C:/src/zz-lanes/4809 for the pattern.
- check.sh <pkg>: congo doc, lists items still missing, extracts the guide's ```cone block to examples/<mod>.cone, congo run, removes it.
  Needs `export CONEC=/c/src/cone/build/x64-release/conec.exe`. DON'T loop it nested inside another loaded-run; a for-loop of
  doc runs I ran in one command was refused "nested 3 deep" (run check.sh one package per call).
- The shell hook refuses `sed -i` and python write-mode open() inline: use Edit/Write tools.
- GPU packages' guide example: a `fn frame(...)` taking device/encoder/target and `fn main() i32 { 0i32 }`, so it compiles without a device.
- Guides end main with `0i32` with no `;` (a `;` gives Error 1510). (fs's guide has `0i32;`: that guide fails to compile; mention to design.)
- Warning 3009 lines in congo doc output come from other packages (gpu, render, richtext...), not these packages.

## Still to do at the end
- `congo test` for each package done (loaded-run, one per call), logs to result.json checks.
- doc/manual/lib-*.html: grep for these packages (terrainlod had none); carry any section into the guide + leave a pointer paragraph.
- new row for packages not done: `pwsh -NoProfile -File C:\src\factory\dispatcher\add-row.ps1 -After 1574 -Brief 'Briefs\row-1481.md' -Title '[docs] packages document themselves, the rest of row 1574: <packages>'`
- quality-pass.md, result.json, PR "(row 1574, part; the rest is row N)". Disagreements found code vs old docs: none so far.
