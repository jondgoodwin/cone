# HANDOVER, lane 4813, row 1566 (render, renderdata docs)
Worktree C:\src\cone-wt-4813, branch lane4813-render-docs (from origin/master ac84d6c36). Scratch scripts + logs: C:\src\zz-lanes\4813.
CONEC=C:/src/cone/build/x64-release/conec.exe ; run `congo doc` in packages/render and packages/renderdata via
loaded-run.ps1 -LrLane <N> python C:/src/cone-wt-4813/tools/congo/congo.py doc.
Before counts: render missing 1215 (all 0 docs), renderdata 93 (logs doc-render-before.log, doc-renderdata-before.log).
## Done (all comment-only, code unchanged so far)
- convert.py: existing `//` above pub items -> `///` (render 743, renderdata 79); fixq/fixq2 repaired apostrophe/backtick damage.
- apply.py + docs.py/docs2.py/docs3.py: drafted /// for every remaining item (470 render, 14 renderdata). EyeShare variants split by hand.
- polish.py: capitalised first word, final period; fixdots.py. norm.py keeps CRLF (working copy is CRLF, index LF). Run norm.py before commit.
- NOT yet re-run: `congo doc` after these edits (expect 0 missing; check warnings, e.g. stray `///` warning 3011 in secondary files? brief: secondary file keeps plain // header).
## Left to do
1. Run congo doc for both packages; fix any missing/warnings (a stray /// the warning finds).
2. Write the //! guides: packages/render/src/render.cone (leading // header ~ lines 1-273 -> //! guide, Markdown, worked example that compiles, implementation-only remainder stays as plain //) and packages/renderdata/src/renderdata.cone (short). Check doc/manual for a render/renderdata section (grep -n render doc/manual/lib-*.html; conc-gpu.html etc.) and point it at the generated page, keeping the anchor.
3. Review pass: docs that say how the code works -> `//`; lowercase/fragment starts remaining (grep '^\s*/// [a-z]'); guess-quality docs in docs.py/docs2.py/docs3.py written from names (e.g. HiZ, TaaPass, Post, LocalShadows internals) deserve a spot-check against code.
4. congo test for render and renderdata (loaded-run); compile each guide's example verbatim; verify non-comment lines unchanged (strip // lines from before/after and diff).
5. Quality pass, PR, result.json with checks table. Other-file headers: secondary files of render (many .cone files) keep plain // headers.
Judgement calls so far: field docs for GPU-object internals are one-line "The X of the Y pass" style; handles' none/isNone documented uniformly.
