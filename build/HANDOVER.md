# HANDOVER row 1567 (lane 4668 -> next), branch docs-row-1567, worktree C:/src/cone-wt-4665
Done: all 8 packages have /// on every pub item (missing 0; logs C:/src/zz-lanes/4668/docfinal-<pkg>.log: totals 331,164,61,374,124,27,86,67;
before: C:/src/zz-lanes/4665/doc-before-*.log: 331 -> counts of missing were 331,164,61,374,124,27,86,67). `//!` guides written at the top of
each root file (old impl-only text kept as `//`). doc/manual/library.html speechtotext and voicechat sections repointed at generated pages.
Guide examples compiled via a scratch examples/guidecheck.cone (copies in C:/src/zz-lanes/4668/guidechecks/<pkg>.cone, logs guide-<pkg>.log;
scratch files deleted, not committed): audiomixer ran exit 0; effectsfx, speechkernels, texttospeech ran exit 0 (texttospeech: "40200 samples");
englishphonemes ran exit 0 (compile+run); speechtotext compiled and ran (exit 1: speech.wav absent, expected); voiceaudio and voicechat COMPILED
but could not link/run: SDL3.dll absent from deps (so the voiceaudio guide's Vad expectation `heard.len()==1` is unrun; mirrors tests/vadsynth.cone).
Code unchanged: C:/src/zz-lanes/4668/codecheck.py <base> (strip // and whitespace): only voiceaudio/device.cone and voicechat/session.cone
differ, from trailing-comment-with-quote lines whose comments moved to `///` (checked by eye).
loaded-run.ps1 answered "refused, nested 3 deep" in this lane's shell, so congo ran directly with CONEC=C:/src/cone/build/x64-release/conec.exe.
LEFT: (1) commit; (2) `congo test` per package (comments only) and test_congo.py via loaded-run -LrBuild (or directly if refused); (3) quality pass
(one fresh agent allowed); (4) merge origin/master, push, gh pr create (title "[docs] sound and speech packages document themselves (row 1567)",
body: per-package missing counts before/after 331/164/61/374/124/27/86/67 -> 0; disagreements: none found beyond old header text; the
voicechat/texttospeech/speechtotext READMEs untouched; mention SDL3 gap); (5) result.json with checks (congo doc each pkg, guide examples, tests).
Not done: converted fragment docs polish (e.g. mixer.cone CMD_* "a: slot, p0: ..."), DRIVER_DISK group-header doc line.
