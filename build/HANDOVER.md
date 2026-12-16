# HANDOVER row 1567 (lane 4665), branch docs-row-1567, worktree C:/src/cone-wt-4665
Done (committed): every pub item of the 8 packages has `///`: existing adjacent `//` comments converted by
C:/src/zz-lanes/4665/convert.py, the rest written from map-<pkg>.txt via apply.py. congo doc after: missing 0 for all
8 (logs C:/src/zz-lanes/4665/doc-after-*.log; before: doc-before-*.log: 331,164,61,374,124,27,86,67). Run congo with
CONEC=C:/src/cone/build/x64-release/conec.exe, from packages/<p>, via loaded-run.ps1 -LrBuild. Warnings 3009 in the voicechat/
texttospeech logs come from englishphonemes/voiceaudio (symbolWord, currencyUnits, punctTagPhonemes, wanted): they exist on
master (seen in doc-mid logs before apply of maps? check by `git stash`-free diff: they are signature-lifetime warnings, not doc ones).
NOT done: (1) the `//!` guide at the top of each package's root file (audiomixer.cone, voiceaudio.cone, voicechat.cone,
effectsfx.cone, englishphonemes.cone, speechkernels.cone, speechtotext.cone, texttospeech.cone): turn the leading `//` header,
and README.md / doc/manual/lib-*.html section where one exists, into `//!` with a compiling example (see row-1457 report
recipe in Ruminations/row-1457-report-2026-12-13.md); keep implementation-only text as `//`. Secondary files keep `//` header.
(2) Many converted docs are fragments copied from old trailing comments (e.g. mixer.cone CMD_* constants "a: slot, p0: ...");
polish where cheap. (3) Check 3 doc lines converted from group headers (e.g. "Which driver SDL is to use" on DRIVER_DISK only).
(4) Prove: congo doc summaries pasted, guide examples compile (put the example in a tests/ or examples file or compile with congo),
full test_congo.py + each package's `congo test` (comments only). (5) Quality pass, PR, result.json with checks.
(6) Verify no code changed: strip `//` lines from before/after and diff, per package.
