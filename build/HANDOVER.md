# Row 1707: what is here for part B (the receiver half), from lane 5808

Part A (the 914 half: an unseen view across an unmarked virtual call) is in this branch and is what the PR lands.
The receiver half (lane 3038's port, 968) is built and **switched off**: `int reshapeAskVirtualRecv = 0;` in
`compiler/c/ir/reshape.c` (declared in reshape.h). Set it to 1 and it:
- makes `flowGateLentAsk` (flow.c) stop skipping a virtual call's receiver and ask a read-only `&<Trait` receiver as a writable one
  (`rcRecvRO`);
- makes `pwShapeCall` (flowpath.c, `sk`) skip the receiver's own owner only where the owner is held in a local's own storage
  (`loanShapeOwnStorage`, flowloan.c) or above the receiver (`reshapeOwnerAbove`), not for every virtual call.

Its reject test is `build/part-b/collection_flow_unseen_virtual_receiver.cone` (its cases.toml entry: category "reject", diagnostics = 5,
description "Row 968: a trait object ('self: &mut' or read-only 'self: &' holding an 'Rc[mut]') or an owned closure, called through the block
that owns it, that replaces its own owner: refused at the call, receiver alone or beside another view"). With the switch on it passes; move
it back to test/cases/collection/ and register it.

With the switch on (lane 5789, log C:\src\cone-wt-5749\build\suite-5789.log, FAILURES at line 3319): 19 existing tests fail and compiling
actorhttp refuses about 80 sites: httpconn (Uni[Layer]: clientconn.cone 184-808, driver.cone 519-2432, serverconn.cone 201-973), httpclient
(client.cone 235,242,343,630: Uni[Http3]), actorhttp (h3adapt.cone 26-149, stream.cone:92, responder.cone:367, serverexchanges.cone:132,
clientquic.cone:24). The 19 tests: closure_dynamic, closure_field_call, ref_owner_field, collection_closure_holds_owner_success,
collection_flow_closure_holds_owner, collection_flow_reshape_global(+_behind,_param), collection_flow_reshape_handed_trait,
collection_flow_reshape_virtual_result, collection_flow_shapekeeping_held, collection_flow_view_shared_path,
concurrency_async_gen_drop_moved, concurrency_import_actorhttp, region_flow_owner_kinds, trait_vref_final, trait_vref_owner_nested, and
collection_reshape_global_behind_held_success, collection_reshape_virtual_result_success, lifetime_band_struct_impl_promises_more (the last
three, and collection_flow_reshape_global_behind above, part A has rewritten, so they now differ). The cause is that `self: &mut` is a shared permission: `self.owned(x)` with
`owned: Uni[fn]` may hold another way back to its owner (968). Design chat's ruling (23 Dec): not a finding; convert to `&uni`
(Briefs\row-uni-last-packages.md), keep each `&mut` form as a reject case, run the sweep (every package, samples, tools/congo, manual
examples, test/, pegasus3d), write `build/refused-sites.md`, report real second holders.

Left open for design chat: the marker side (rows 1105, 1106, 1125: a function value or read-only virtual that stores into a global, inside a
`ShapeKeeping` value). Counting it at reach refuses `TextError`/`ContextError` as `AnyError` in every program that imports collections (the
trace and region hooks are globals reaching List/String): design chat ruled that out on 1 Dec. It needs a marker on function-reference types.
