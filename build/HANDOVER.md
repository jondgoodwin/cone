# HANDOVER (lane 4527, row 1461) - branch lane-4347-congo-doc, worktree C:/src/cone-wt-4347
Brief: Briefs/congo-switch-2026-12-13.md, row 1461. Env: build/env.ps1; build the Cone Congo with
`pwsh -NoProfile -File build\b.ps1 build\cbN.log` (PowerShell tool, NOT Bash: loaded-run refuses nested from bash);
run tests with `pwsh -NoProfile -File build\prove.ps1 build\tN.log "Scenarios.test_name"` (uses CONGO_EXE=tools/congo/build/debug/congo.exe).
Bash hook blocks in-place edit scripts; use the Edit tool.

## Done (part 1: `congo doc`)
- tools/congo/src/doc.cone (new): port of tools/library/build_docs.py (markdown, inline, summary, page, missing-docs text), cmdDoc [--open] [--all].
- build.cone: Session.docs, checkPackage(..., docs=""), compileUnit docsTo -> conec --docs, runConecDocs writes stdout to build/doc/<name>.json.
- congo.cone: `doc` command in list/usage/help/flags (doc accepts -D, --no-cache; also --release leniently).
- Page written with CRLF on Windows (as Python write_text).
- Proof on master: build/prove-master-4360-2245.log (5 fails: doc invalid choice, SharedLibraries). On head: build/t1.log doc test OK.
  Byte-compare congo.py vs Cone congo doc on fs,json,collections,http,regex: html/json/css all same (build/cmp/py-* vs cone-*).
- test_congo.py: skipIf removed from test_doc_... and the SharedLibraries class (class un-skipped but shared libs NOT yet implemented, so it fails now).

## Left (part 2: shared libraries over a folder) - plan
congo.py: SHARED_FOLDER=".congo-shared", shared_folder(folder, mode) = folder/.congo-shared/<modefolder>-<sha256(settings json)[:8]> (only when >1 manifests);
Session.home(pkg): shared and pkg.key != own and not lone -> shared/<name>-<sha256(str(root))[:8]> else out;
prepare_package/prewarm_imports (compile libs that tests/examples import which the package build did not, announce=False);
run_packages_in_parallel builds all packages sequentially first.
Cone plan:
1. Registry (registry.cone:552, built at registry.cone:597) gets `shared: Path`, `own: String`.
2. order.cone includeFor(pkg,out) used in description(), emit(), build.cone:442 key -> new includeIn(reg,pkg,out) returning home/<name>.cone.
3. build.cone compile(): for a non-top unit, dest = home when sharing (compileUnit's own includeFor at line ~356 uses dest).
4. test.cone testPackage gets a shared path, sets s.reg.shared/own (own = pkg key) after s.reg.add; cmdTest computes shared when manifests.len()>1 (or env CONGO_SHARED in a child).
5. Parallel path (jobs.cone runPackagesInParallel; children are separate `congo test` in each package folder): the parent first builds each package + prewarms sequentially in-process
   (testPackage's build step + prewarm over tests/examples via lonePackage/restore/buildOrder/compile(order minus top, announce=false)), then children inherit env CONGO_SHARED (env.set before starting threads).
Tests: Scenarios.test_doc_*, SharedLibraries (all), whole test_congo.py under CONGO_EXE (compare to baseline), then `congo doc --all` from both Congos identical (long; sample + one full run).
Then: README line (tools/congo/README.md lists doc/shared as congo.py-only), report Ruminations\row-1461-report-2026-12-14.md, result.json checks, PR.

# HANDOVER 2 (lane 4528, row 1461) - shared libraries done
Commit 563ab4cea (+ README edit and build/docall.ps1 committed after). Implemented in Cone Congo: Homes (order.cone), Session.homes/built/failed + RunMemory/shareSession/handBack (build.cone), prewarmImports/prepareShared + cmdTest sharedPath/CONGO_SHARED (test.cone), jobs.cone passes CONGO_SHARED.
Proof on head (before README edit, same Cone code): tools/congo/build/s2.log = SharedLibraries 4 tests OK (Ran 4 tests in 2507s; the machine is very slow, each test ~8 min). Doc test OK earlier: tools/congo/build/t1.log. Master-fail proof: build/prove-master-4360-2245.log.
Background jobs I started will be KILLED at lane end; the successor must rerun:
 1. `pwsh -NoProfile -File build\prove.ps1 build\r1.log "Scenarios.test_doc_writes_json_and_html_for_a_two_module_package Testing.test_quiet_class_runs_only_when_the_parallel_phase_is_over Testing.test_only_tests_the_named_packages_of_a_folder"` (log tools/congo/build/r1.log; checks --jobs path with prepareShared, quiet, --only). Run via run_in_background, timeout 3000000, poll <2min loops.
 2. `pwsh -NoProfile -File build\docall.ps1` (python vs cone `doc --all` into build/cmpall/{py,cone}; logs build/docall-*.log, docall-cmp.log ends with "done"; check packages/*/build/doc is where pages go, else adjust Collect). Needs identical output.
 If time allows, whole test_congo.py under CONGO_EXE is hours on this machine: instead run the classes Scenarios (doc tests) + Testing + SharedLibraries; say so in the report.
Then: report Ruminations\row-1461-report-2026-12-14.md, result.json (outcome pr, checks table), merge origin/master (check conflicts), gh pr create.
Judgement calls: shared folder name uses sha1 of settings/ pkg root (not congo.py's sha256) so names differ from congo.py; parent builds+prewarms in-process then children inherit CONGO_SHARED; failure/built memory (RunMemory) is per `congo test` process, handed back after the package build only.
