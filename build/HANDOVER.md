# HANDOVER lane 4650 -> next, row 1563, worktree C:\src\cone-wt-4646, branch docs-geom-1563
Read lane-4646.md first (tools in C:\src\zz-lanes\4646: convert/miss2/inject/addguide/guidecheck.sh/rep.py; `rep.py file old new [old new...]` takes ONE file only and replaces everywhere). Write files with the Write tool; a Bash command containing `sed -i` anywhere is blocked whole. Guide example: `//!` fenced block, use `let`/`var` (not imm/mut); addguide.py then guidecheck.sh (can take >2 min: run it in a tool call with timeout 240000).

## Done (0 missing by miss2.py; guide example compiled and run; committed)
Earlier (4646): genwalk, genuser, noiserock, leafrosette, meshsolve, sdfmesh, morphogen, autolod, noise, meshedpart.
This lane: starship (program: header prose, no example), quadremesh, mesh, skinmesh, surfacepatterns, sdf, sculptbrush.
weberpenn: all items documented (miss2 0) and committed, but NO guide example yet (add_weberpenn.txt: grow(&TreeParams) then branchMesh(&tree,&TubeParams()) / redMaple(seed,height); see tests/trees.cone).
Disagreement found: weberpenn.cone header said `treeMesh`; code is `branchMesh` (tube.cone docs fixed to branchMesh; the header line list is the file list, restored).

## Still mechanical only (comments above pub items are ///; the rest and the guide to write)
geomath 171, vector2d 110, msdftext 118, shapefit 82, splinetrack 63, navmesh 235, keyframetracks 206, sculpt (not begun, 753 pub).

## Before the PR
per-package `congo doc` summaries (before: from lane-4646.md counts, after: rerun), 'x' single quotes to backticks in /// and //! lines of the finished packages, check docs obey the ruling (compiler source file/function, bug or row names stay `//`), manual `grep -l <pkg> doc/manual/lib-*.html` for each package (step 2, not looked at yet), strip-`//` diff check, full test_congo + the group's package tests, then PR listing the packages not begun.
