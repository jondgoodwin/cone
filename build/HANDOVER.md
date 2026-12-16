# HANDOVER lane 4726, row 1590 (part C only: uilayout, msdftext, facerig `&uni`)
Worktree C:\src\cone-wt-4726, branch lane4726-uilayout-uni, head c24731d30 (+ checkpoint). Scratch C:\src\zz-lane4726-s:
env.ps1 (compiler/LIB env), pkgtest.ps1 <pkg> <tag> (congo test via loaded-run -LrBuild, log build\<pkg>-<tag>-4726-HHmm.log),
build.ps1, hoist.py (hoists later args reading ui into lets, from an error log; run ONCE per log, line numbers go stale),
iter.sh, putfix.py. The shell hook blocks inline python writes: write scripts with the Write tool, edit with Edit.
Compiler: copy of C:\src\cone's (base = master 273b341b4), no compiler change.
## Done
- uilayout src+tests+examples: ui/m/self/out `&mut` -> `&uni`, `&mut ui` calls -> `&uni`; later arguments that read ui hoisted to `let`s (~45 sites, incl. layout2.cone place(), layout.cone layout()); tests/examples `ui.inv.put(ui.inv.newItem(..))` split (item1..).
- Result: `congo test` in uilayout: 13 tests pass, 3 examples build (build\uilayout-after6-4726-1708.log); baseline 13/13 (build\uilayout-base-4726-*.log).
- Judgement call: hosted.cone hostedSetDraw builds a fresh DrawList and `hosted.set(d, HostedWidget(...))`: List's `&[]` is `self: &mut` only, so a `&uni` method (DrawList.clear/append) can't be called on an element in place (Error 1034). Costs one DrawList alloc per call (per frame per hosted node: textedit, uipickers). Report it as a library limit / suggestion.
- Still `&mut` in uilayout: node.cone `&[]` returns `&mut Node` (pool rawAt: shared by nature, returned reference).
## Left
1. Stale comments: widgets2.cone 209 and ~755 ("'ui' is &mut ..."), uilayout.cone doc lines 15-23 (`&mut ui` examples; `drawUi(&ui, &mut list)`, `layout(&uni ui, &mut measure)` -> &uni).
2. msdftext (atlas.cone 105,199,215; layout.cone 153; msdf.cone 60,67; doc comment msdftext.cone 34-46 is for device/encoder, leave) and facerig (bind.cone 25,33; blink.cone 49-97; gaze.cone 132; rig.cone 157-201,272-275; rng.cone; spec.cone 116,138; speech.cone 309,350) `&mut` -> `&uni` where one holder; callers in pegasus3d (C:\src\pegasus3d) must still check: leave a signature and log it where a caller there doesn't. Log each line left `&mut`.
3. Run tests: dependents of uilayout: editgizmo, textedit, uipickers (they call uilayout; their code already says `&uni Ui`) + msdftext, facerig and their dependents; check pegasus3d callers of uilayout (`grep -rn "uilayout" C:\src\pegasus3d`).
4. Doc: grep doc/ and compiler/c/doc for uilayout `&mut` signatures. names-check.ps1 not needed (no new names).
5. Finish: merge origin/master, git status --ignored packages/, push, gh pr create, report with checks table, "Shared mutable" none new, result.json.
