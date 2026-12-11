# HANDOVER row 1409 (lane 3978 -> next) -- worktree C:\src\cone-wt-3970, branch lane-3970-life-r2

## Done (all committed; head = git log -1)
- Tests test/cases/lifetime/lifetime_param_own_* (6 scenarios); master proof log build/master-proof-3970-2.log.
- generic.c genericInstanceArg: every type arg renamed '+T (except a trait's params, left erased).
- lifetime.c: pair ('+I,'+*) added for fn type params bound by a generic trait (lifeBoundsTraitRelate); lifeOrdered: such a pair
  outlasts every '+T AND the unnamed lifetime (NULL). Cause found: instance method sigs have T's borrows unnamed (erased), so List.from's
  result `List` was unnamed. With this, iterator_from + temp_refused + the 6 own tests all PASS.
- nameuse.c cloneNameUseNode: a bare generic type name (`self: &mut List`) inside its own instance gets lifeuse typeargs (the renamed
  args), so Self holds '+T like `value: T` (else every List.push body was refused 1085). 
## State: `python test/run.py lifetime` (log build/new-3978-2.log): 652 runs, 37 FAIL (55 before the nameuse.c fix)
- 25 are `lifetime_arena_refuse_*` + `lifetime_free_elem_pop_push_refused`: ACCEPTED now but must be refused (UNSOUND regression:
  arena/final checks presumably key on the unnamed lifetime of a type arg's borrows; now '+T escapes them). Look at arena final checks
  (grep -n "final" compiler/c/ir/flow*.c, lifetime.c) and treat '+T like unnamed for them, or find what arg-renaming loses.
- 8 are MOVED (refused, but diagnostic at another line; maybe just cases.toml/annotation updates -- check each is the same error).
- 1 REFUSED wrongly: lifetime_bound_generic_inferred_no_band (1064 `*dst = e` in a generic with unbounded T; expected accepted).
- Other test/run.py groups, test_congo, packages `congo test` NOT yet run. Report every new package refusal; don't edit packages.
## Left: fix the above; full suite; packages; docs (flow.md "Named lifetimes", lifetime.h comment, design note "Where it is not yet
  enforced"); a trait method agreement test ('+T parts compared alike; trait instances currently erased -- judgement call to report);
  PR. If the arena regressions prove deep, stop and report to design chat (spec says "where code disagrees with the report, stop and report").
## Judgement calls: trait instances stay erased; '+* wildcard pair (not in the spec) for trait-bound fn params; NULL covered by it;
  nameuse.c Self typeargs.
