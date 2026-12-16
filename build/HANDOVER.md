# HANDOVER row 1564 (lane 4703) - docs for motion packages
Branch docs-1564-motion, worktree C:/src/cone-wt-4703. Committed and done (missing docs before -> 0 after, congo doc no warnings, guide example compiled via temp tests/zzguide.cone then removed, package tests ok):
 animlayers 66, bonepose 68, walkgait 63, leggedgait 158.
LEFT: wingflight (166), handpose (181), tweenstack (342); poseik (141) waits for row 1561 (still building at start) -> if unmerged, add a follow-up row `add-row.ps1 -After 1564 -Deps 1561` (check lane-queue first for an existing row).
No manual lib-*.html sections exist for these packages (grep found none).
Tools (scratch C:/src/zz-lane4703): show.sh <pkg> (fresh congo doc + list missing items with proposed docs from existing comments);
 ov_<pkg>.txt lines `Item.path|doc text` (\n = new line; a line starting `~` = plain // note, emitted BEFORE the /// lines);
 conv.py <pkg> apply (needs FRESH build/doc/<pkg>.json: run show.sh first, and again after any git checkout);
 guide.py <rootfile> g_<pkg>.md [r_<pkg>.txt] replaces the leading // header with the //! guide + // remainder;
 ex.py <pkg> writes the guide's first ```cone block as tests/zzguide.cone; run `python C:/src/cone/tools/congo/congo.py test` in the package (fails only "no expected output" = it compiled and ran), then delete the file.
Run congo directly (loaded-run.ps1 refuses as nested). The shell hook blocks sed -i and inline python/heredoc writes: use Edit/Write tools or script files.
Cone literal gotcha: use 1.75f / 1.f / 60.f in examples (f64 default fails).
Group-comment gotcha: a section-header comment (// The flap) directly above the first field gets taken as its doc: override it.
Report needs: before/after counts per package, disagreements (none found so far), checks table, PR body, left[] for poseik and others.
wingflight: was reading wings.cone/aero.cone to write ov_wingflight.txt (not written yet).
