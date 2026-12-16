# HANDOVER, lane 4644, row 1562 (brief: C:\Users\jondg\MyDrive\Incubator\Cone\Briefs\row-1481.md)
Worktree C:\src\cone-wt-4644, branch lane4644-docs-g5 (from origin/master c0c373406). No PR yet.

## Done and committed (congo doc missing = 0, no warnings; guide examples compile)
- retry 13/16 (had/missing) -> 29/0. Guide example had a stray ';' (Error 1510), fixed. Private enum Shape's variants are counted as pub by congo doc, documented anyway (finding).
- audiodevice 0/16 -> 16/0. Example compiles (congo run of it stops at link: SDL3.dll absent here).
- archivestage 0/19 -> 19/0 (examples compile and run; package tests 8/8). Guide in archivestage.cone covers extractor.cone and zipsource.cone (secondary files keep plain // headers).
- controls 0/63 -> 63/0. Example compiles, SDL3.dll absent so not run.
## In progress: input (0/93 before)
- conv.py already turned 86 comments into ///; 7 missing remain: actions.cone:28 Action.index, :41 ActionValue.y, :45 zero(), :50 Binding.source, :139 isEnabled; latency.cone:18 LatencyLog, :24 init. (Run `python C:/src/zz-lane4644/missing.py input` after `congo doc`.)
- Guide is spliced into input.cone (UNCOMMITTED check: header lines 1-51 replaced by C:\src\zz-lane4644\input-guide.md). Its example needs `import sdl` etc; check with ex.py (see below); example uses Input.apply/InputEvent.keyEvent/ctx.axis2 - verify types compile. The old `mod input;` line must still follow the guide.
## Not begun (list in PR/report as later row): audiomixer 331, voiceaudio 164, voicechat 61, effectsfx 374, englishphonemes 124, speechkernels 27, speechtotext 86, texttospeech 67, bpetokenize 46, llmkernels 20, llmreference 98, llmrun 130, llvmc 144, imagedecode 109, gltfimport 245 (pub counts). Brief says no helper agents before 16 Dec 11:00 apart from the quality pass.
## Tools (C:\src\zz-lane4644): missing.py <pkg> (list missing, reads build/doc/<pkg>.json after congo doc); conv.py <pkg> (plain // above missing pub items and trailing field comments -> ///; rerun after congo doc); splice.py file N guide.md (lines 1..N -> //! guide); ex.py pkgdir src.cone (writes tests/zzguideN.cone from //! fences; add `fn main` if absent; run `congo test zzguide`; delete the tests/zzguide* afterwards).
## How to run
export CONEC=C:/src/cone/build/x64-release/conec.exe; python C:/src/cone-wt-4644/tools/congo/congo.py doc|test (from the package folder; loaded-run.ps1 answers "nested" from this shell). The shell hook blocks in-place edits by shell/python open-write in commands: use Edit/Write and script files. Count header lines exactly before splice (controls: I once ate the mod line).
## Still owed before the PR
Full test_congo (python test/test_congo.py after merging master), congo test of the group's packages done, strip nothing but comments check (git diff non-comment lines unchanged), the PR body: before/after counts above, disagreements (none found beyond retry's example), design questions (none), unconverted packages; doc/manual has no lib-* section for these packages (none to repoint). Quality pass per C:\Users\jondg\.claude\scripts\quality-pass.md.
