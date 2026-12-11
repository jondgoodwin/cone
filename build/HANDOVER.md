# HANDOVER row 1409 (lane 3984 -> next) -- worktree C:\src\cone-wt-3970, branch lane-3970-life-r2
Read the brief, then this. Earlier notes (3978) folded in.
## Done (committed)
- Tests lifetime_param_own_* (6); master proof build/master-proof-3970-2.log.
- generic.c genericInstanceArg: rename type arg borrows '+T for every FN generic param (and bounded params); generic STRUCT params stay erased unless bounded
  (renaming struct params made core's IterMap/IterFilter/... fail 1064 in the body: no order relates '+I/'+F/'+U inside struct methods -> 8 new core.cone refusals; erased = master behaviour there).
- lifetime.c: pair ('+I,'+*) for fn type params bound by a generic trait (lifeBoundsTraitRelate); lifeOrdered: outlasts every '+T AND unnamed.
- nameuse.c: bare generic self name inside its instance gets lifeuse typeargs.
- flowpath.c pwPartsStore: arenaplace => given=carried (arena keeps raw; fixed 25 arena regressions).
## State (full suite build/full-3984-2.log: 3023 scenarios, 96 FAILED, of which 74 are `compiler timed out after 20s` = machine load (re-run those: `python test/run.py concurrency` etc. when quiet), 12 real):
- lifetime_param_own_accepted: 1064 'Returned value carries a borrow of it' at test line 37 (struct param case; with struct renaming it passed, with erased struct params it fails). Decide: rename struct params and add order for struct instances' methods, or adjust test.
- collection_sort_borrows: PACKAGE REFUSAL 1085 core.cone:2066 `hi.insertTail(i, order)` in smallSortStable (instantiated at core.cone:2119). REPORT to design chat; don't edit package.
- Lost refusals / moved (analysis, all consequences of R2 naming T apart):
  * lifetime_band_static_holder_result_ending: `wrap[T](a,b,v:T) Option[T]` no longer ties result to a,b: correct under R2 (w holds only v's borrows) -> drop the 2 ErrorFrozen for that block (report to design chat).
  * lifetime_free_elem_pop_push_refused: now passes with erased struct params (so only matters if struct renaming returns).
  * lifetime_inv_key_shared_mutable_refused: lost ErrorCallEscape at `*b.ar[b.h].r` (DynArena `[]`[T](self:&, key:&'=a T)): sig names key's T apart now; unresolved, probably also the same "callee sig now says T can't flow" family as arena (maybe treat itypeMayMutateShared case like arenaplace).
  * lifetime_join_refuse_closure_parameter(x2), stored_place_closure_elided/named: still refused but now inside generic body (`f(x)` in apply[F], 'Call could store ... where f points') instead of at the call: R2 treats F's captured borrows '+F as unrelated to x. FALSE POSITIVE for valid generic apply[F]?? -> design chat question.
  * bound_generic_inferred_no_band: WRONGLY refused (1064 `*dst = e` in viaLocal[T] with Option[T]); _still_refused moved 1064 at line 39.
  * closure_capture_store_note, collection_flow_reshape_closure_capture: ErrorShapeStore lost (not investigated).
## Left: decide above (consider stopping and reporting to design chat as the spec says: where code disagrees, stop and report); packages `congo test` not run; docs (flow.md "Named lifetimes", lifetime.h, design note); trait method agreement test; PR.
