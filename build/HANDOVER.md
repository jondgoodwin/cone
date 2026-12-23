# HANDOVER, lane 6004 (row 1714, part B; successor of 5999), written at ~120k context

Worktree C:\src\cone-wt-5995, branch lane-5995-unseen-recv. Compiler build/x64-release is built from this branch (frame fix pwIsAsyncFrameSelf in flowpath.c).
Scratch C:\src\zz-lanes\6004 (ann.py: append `//~ Err "sub"` on lines; setdiag.py: change `diagnostics = N` of a scenario). NOTE the destructive-file hook blocks
`sed -i` and inline python writes; use the Edit/Write tools. NEVER run bare `python` (it opens a REPL and errors).
Helpers in build/ (git-ignored): `bash build/lr6.sh build/run6.ps1 <pkg> "<congo args>" <tag>` (congo check / "test --no-run" / "test" of a package through loaded-run lane 6004,
log build/r6-<pkg>-<tag>.log, `python -I build/errs.py <log>` lists errors); `bash build/lr6.sh build/run1.ps1 <scenario>...` = `python test/run.py <scenarios>` via loaded-run;
`bash build/cc.sh <file.cone>` = conec --checktree on one file (an "Error 1002 Could not emit obj" at the end is harmless: no check errors before it).
Earlier handover (5999) is still the account of httpconn/httpclient/actorhttp/h3adapt source changes: see git log of this branch; that note's items 1-9 are below as updated.

## Done by 6004 (committed 3f7cf6d1b)
- congo check clean: chatapi httpdecode metrics ratelimit stages tls archivestage h3driver. test --no-run clean: chatapi httpdecode metrics ratelimit stages tls archivestage httpconn.
- Tests, all pass when run alone through test/run.py: closure_field_call (viaRef uses a local `let keep = b.shared;`; the owner moved into a `Keeper` struct with `press(self: &uni)` and
  `viaUni(k: &uni Keeper)`, because a `&uni` lent of a Button (which holds a `&<mut fn`) is Error 1168 after any other borrow lent to a call; viaMut stays `&mut`), new
  closure_field_call_reject (2 diagnostics), the 8 reject tests' new annotations + counts (collection_flow_closure_holds_owner 4, _reshape_global 8 (53 re-annotated, +62),
  _reshape_global_param 7, _reshape_handed_trait 17, _reshape_virtual_result 9, _view_shared_path 19, _shapekeeping_held 10 (3 new 1339 + the 1500 at line 97 re-annotated to
  "Handing holds a virtual reference": its text is no longer "in `poke`"), region_flow_owner_kinds 21), trait_vref_owner_nested (cases 1,4,5,8,9,10 `show(self: &uni)`; case 4 via
  `items.getUni(j)`; cases 2,3,11 `show` return 1u64 and 5,6 closure bodies return 1u64: those calls are in new reject test trait_vref_owner_counted (6 diagnostics, includes the
  `two counted owners` case), trait_vref_final (counted-small prints 12 without calling `d.look()`; that call is the last case in trait_vref_owner_counted).
- Finding (closure env, report in the PR): a call of a captured `Uni[..]` in a closure BODY (`fn() [h = make5()] u64 { h.show() }`, `[var h = g] { h() }`) is Error 1339 even with a `&uni`
  method: the closure's own env is a shared path. Pinned as refused in trait_vref_owner_counted cases 5 and 6. Same as sqlite.cone:728 / pegasus3d accounts.cone:1503.

## NOT done (left)
1. httpclient `congo test --no-run`: 2 tests fail to build: packages/httpclient/tests/coredrive.cone and origindrive.cone: `r.core.on(&e, &r.fk)` / `r.core.next(&r.fk)` need `&uni r.fk`
   (core.cone `next/on[F](self: &uni, f: &uni F)`, 20 sites; `r: &uni Rig` and `fk` a field: use `&uni r.fk`; when 1168 comes, read into a local first). `python -I build/errs.py build/r6-httpclient-nr.log`.
2. test --no-run of actorhttp and h3driver (the batch that ran them was lost: `bash build/lr6.sh build/run6.ps1 actorhttp "test --no-run" nr` etc., watch for tests/examples using the changed
   signatures), then `congo test` (CONE_DEPS etc. are set by run6.ps1) for httpconn, httpclient, actorhttp, h3driver.
3. pegasus3d check-tree (C:\src\zz-lanes\5995\check-tree.ps1, tree C:\src\pegasus3d-wt-5995; pkgs browser,guidebrowser,pegasus,accounts,accountservice,pegasuscore,pegasusserver,worldstore).
   Package/pegasus3d sites that need the closure-env finding: sqlite.cone:728 (`let r = w(c)` in transactIn[T]) and accounts.cone:1503; report as open finding (design chat), or recode.
4. Whole suite `python test/run.py` through loaded-run (run_in_background, build/lr6.sh build/run1.ps1 with no args or the old build/run-suite-5999.ps1), expect only the same list as before fixed.
5. `git diff origin/master HEAD -- 'packages/*.cone' | grep -E '^\+' | grep ' as &uni'` none; build/refused-sites.md judgement per site (all one holder; Arc[imm] connector in clientquic is `&imm`, not a reshape holder);
   design notes check (references-and-regions.md ~468, mem-shape.html, flow.md, mem-permissions.html say the receiver ask is on); PR (per-package table), result.json (left: closure-env finding), quality-pass.
