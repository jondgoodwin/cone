# Row 1456 handover (lane 4274 -> successor)
Worktree C:\src\cone-wt-4268, branch lane-4268-doc-comments. Brief: C:\Users\jondg\MyDrive\Incubator\Cone\Briefs\row-1456.md.
NOTE: build/HANDOVER.md is TRACKED on master (stale). Before the PR: `git checkout origin/master -- build/HANDOVER.md`.
Hooks block `sed -i`, python `open(...,'w')`, and NEVER run `python -` with a heredoc (REPL, hangs): use Edit/Write tools and script files.
Run loaded-run.ps1 from the PowerShell tool (from Bash it says "nested 3 deep"). Build: `pwsh -NoProfile -File C:\src\zz-cone-module-tools\loaded-run.ps1 -LrBuild -LrLane <N> build\cone-build.bat`. Tests: `python test/run.py --conec build/x64-release/conec.exe <names>`. Machine is loaded: suite scenarios time out at 20s; use `--timeout 120 --compile-timeout 120`.

## Done (all committed)
- Lexer: only `///` and `//!` runs; WarnDocStray 3011 (stray `///`, late `//!`); iocore stray `///` fixed.
- `conec --docs` (and `--docs-public`) JSON, incl. submodules (sweep of pgm modules owned by root) and mod-trait members (ModTraitNode.spans). Attributes cannot sit before an item in Cone (they follow the keyword, lexer drops unknown ones), so the "attribute between doc and item" case is untestable; say so in the report.
- Tests (pass on head, lexical group): lexical_doc_runs (stray `///` -> `//`), lexical_doc_comments (new run.py target "docs"), lexical_doc_warn. Prove-first on master compiler: C:/src/zz-lanes/4274/master-proof2.log (master `--docs` prints nothing; master gives 0 warnings on lexical_doc_warn vs 3 on head).
- `congo doc [--open] [--all]` (tools/congo/congo.py: DOCS_OUT, run_conec_docs, doc_package, cmd_doc), tools/library/build_docs.py (own Markdown renderer: no `markdown`/`mistune` installed). Golden tools/congo/golden/doc_two_modules.json + test_doc_writes_json_and_html_for_a_two_module_package: passes (log C:/src/zz-lanes/4274/congo-test-doc.log). `congo doc` on packages/fs: log C:/src/zz-lanes/4274/congo-doc-fs.log, html C:\src\cone-wt-4268\packages\fs\build\doc\fs.html; fs missing docs: 0 with / 74 without public (field 13, fn 53, struct 8). (That run predates the submodule fix; rerun for the final numbers.)
- Full suite on head: C:/src/zz-lanes/4274/suite-head.log: 3027 scenarios, 3077 passed, 110 FAILED, ALL 110 are "timed out after 20s" under load; names in C:/src/zz-lanes/4274/failed.txt.

## Left to do
1. Re-run the failed names with long timeouts: `python test/run.py --timeout 120 --compile-timeout 120 --conec build/x64-release/conec.exe $(cat C:/src/zz-lanes/4274/failed.txt)`; expect all pass (else compare against master binary with --allow-stale).
2. `python tools/congo/test_congo.py` (whole file; set CONEC env to the head conec; slow) or at least the check/doc tests.
3. Docs: new compiler/c/doc/phases/docs.md (JSON schema contract: schema 1, package, modules[path,file,doc], items[kind,name,path,visibility,signature,doc,file,line,members]; kinds fn global field variant struct enum trait alias const macro mod-trait actor actor-trait; doc is marker-stripped Markdown; private included; --docs-public filters); update compiler/c/doc/phases/parse.md ~line 1482 ("no spelling is decided", comment runs now only `///`/`//!`, lexDocCheck, WarnDocStray 3011); manual: doc/manual/syntax-lexical.html after the comment list (~line 906) add a "Doc comments" `<h3>` with the rule and one `///` and one `//!` example.
4. Whole-tree warning check: `congo doc --all` or conec --docs over packages shows no 3011 warnings (python tools/congo/congo.py doc --all from repo, CONEC set); packages/actorhttp/tests/routedh3.cone `///` attaches fine.
5. Report C:\Users\jondg\MyDrive\Incubator\Cone\Ruminations\row-1456-report-2026-12-13.md (changes, JSON schema, Markdown route = own renderer, fs summary, judgement calls: `////` not doc; plain `//` between breaks attachment; one warning code 3011 for both cases; reused existing --docs option names; module doc = all `//!` runs before first item; evidence table). Commit, merge origin/master, rerun checks on head, push, `gh pr create --base master`, result.json in C:\src\zz-lanes\<lane>. 

## Judgement calls
See above; also mod-trait members got spans (needed so their `///` attach).
