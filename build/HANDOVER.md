# HANDOVER, lane 4877, row 1571 (characters docs)

Worktree C:\src\cone-wt-4877, branch lane4877-docs-characters (not pushed yet). Brief: Briefs\row-1481.md. Deps 1590/1596 are merged, so the whole group is in scope.

## Done (committed)
- Mechanical pass on ALL six packages (comments above `pub` items and trailing comments on pub fields/consts became `///`; 620 conversions). Tool: C:\src\zz-lanes\4877\conv.py (already run; do NOT rerun).
- boidflock, creaturerig, livingbody are finished: missing docs 0, no warnings, guide example compiled via ex.sh (logs in C:\src\zz-lanes\4877: doc-<pkg>-before.log, doc-<pkg>-after.log, ex-<pkg>.log/.cone).
- Before counts (missing/all public): facerig 388, humanbody 332, livingbody 204, npcbehave 240, creaturerig 114, boidflock 46. After: boidflock 0/46, creaturerig 0/114, livingbody 0/204.
- Counts after the mechanical pass only (log doc-<pkg>-mid.log): npcbehave 170 missing, humanbody 159, facerig 204.

## Left: npcbehave, humanbody, facerig docs + their `//!` guides; then congo test of all six; manual sections; PR.

## Tools (C:\src\zz-lanes\4877)
- `bash doc.sh <tag> <pkgs...>`: congo doc per package with log doc-<pkg>-<tag>.log; the tail has the counts.
- `python miss.py <pkg> [file.cone]`: lists missing public items as `file line kind path` (reads packages/<pkg>/build/doc/<pkg>.json from the last doc run).
- `python ins.py <srcdir> <spec>`: spec lines `<file> <line> <doc text>` (repeat a line number for more lines, empty text for a blank `///`); inserts `///` above that line with its indent. Run once per spec on the miss.py line numbers (it works bottom-up). CAUTION: a struct listed missing has no doc itself, and its first field is on the next line; a doc for the struct goes at the struct's line. I misaligned BreathBones once; warning 3011 ("documents nothing") shows it.
- `python guide.py <root.cone> <guide.md> [notes.txt]`: replaces the header before the first `mod ` line with the guide as `//!` and the notes as `//`. See guide-boid.md / guide-living.md for the shape.
- `bash ex.sh <pkg>`: extracts the guide's first ```cone block word for word into tests/zz_guide.cone, runs it via congo test, removes it; log ex-<pkg>.log. The example's last expression must have no `;` (`0i32`).
- A hook blocks python that opens a file for writing inline in a shell command, and `sed -i`; keep scripts in files and use the Edit tool.
- congo needs CONEC=C:/src/cone/build/x64-release/conec.exe (doc.sh and ex.sh set it). Everything through loaded-run.ps1 -LrLane 4877.

## Remaining steps
1. For each of npcbehave, humanbody, facerig: `miss.py`, read the source around the items, write a spec file, `ins.py`, write the guide (carry the old header comment's user-facing content; the file list stays as `//` notes), `guide.py`, `ex.sh`, `doc.sh after` (0 missing, no warnings).
2. Skim `git diff origin/master` for `/// ` lines that start lower case, are fragments, or say how the code works (move those to `//`).
3. Manual: grep doc/manual/*.html for the six package names; where a section exists, replace it with a short paragraph pointing at the generated page, keeping its anchor. (Not looked at yet for any of the six.)
4. `congo test` for each of the six packages (via loaded-run, log in the lane folder); name any that cannot run.
5. Check non-comment lines unchanged: strip `//` lines before and after and diff, per file.
6. Merge origin/master, push, `gh pr create --base master`, title "[docs] characters (row 1571)", body: per-package missing counts before/after, disagreements between code and old docs (none found so far), anything not describable without explaining how it works (none so far). Leave full test_congo to the gate.
7. result.json with checks (doc per package, example per package, congo test per package) and `left: []`.

## Update, lane 4881 (second handover)
- npcbehave DONE (doc 0 missing, guide example ok: ex-npcbehave.log, doc-npcbehave-after.log). Committed.
- humanbody: ALL missing docs written by spec files spec-hb1..3 + hand fixes (uncommitted before this commit -> now committed wip). STILL TO DO for humanbody: the `//!` guide in packages/humanbody/src/humanbody.cone (old header has 7-step overview + conventions + file list: carry into guide-hb.md, file list to notes-hb.txt, `python guide.py <root> guide-hb.md notes-hb.txt`), an example (e.g. `let set = buildBlendSet(MALE, 1u32); let b = personBody(&set, &averageMan());` check tests/people.cone, tests/blends.cone for cost/API; keep it cheap), `bash ex.sh humanbody`, `bash doc.sh after humanbody` (expect 0 missing, no warnings: check for 3011 'documents nothing' from misaligned spec lines).
- facerig: untouched since mechanical pass (204 missing). Do all of it.
- New tools in lane folder C:\src\zz-lanes\4877: show.py <pkg> <file.cone> (missing items with source line; run from that folder; line numbers are from the last doc run, so apply the spec BEFORE hand edits shift lines), fixhdr.py (turns `/// ---- x ----` section headers plus the blank `///` after into `//`; run after ins.py on each package's src files). The mechanical pass leaves traps: a `///` block above a group of consts/struct fields belongs to the first item only (grep for fragments ending in `,.` or a trailing `//` continuation line, 'Their ...', lower-case starts); a group description that sits above private consts must move onto the struct.
- Hook blocks python that writes files from a shell heredoc; use Edit/Write tools for scripts and spec edits.
- Still left after docs: manual (grep found no humanbody/npcbehave section in doc/manual; check facerig), congo test for all six, skim `git diff origin/master` for bad `///`, merge master, PR, result.json.
