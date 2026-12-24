Data flow analysis enforces Cone's ownership rules: what moves, what is
counted, what is released, and where a borrow may not reach. It is the part of
the compiler least like other languages and the least guessable from the source.

Read this before changing anything about ownership, moves, aliasing, drops, or
borrow lifetimes — and read "What a reader from Rust will get wrong" before
assuming it does anything a borrow checker does. Most of it does not; the loan
walk, which freezes a borrow's source, does some of it, for some borrows.

*Provenance: read from source; the defects in Hazards were measured by reading
emitted LLVM IR, and the claims about what is **not** enforced are corroborated
by test scenarios asserting the absence. See
[Measuring](../diagnostics/measuring.md).*

## Principles — [derived]

⚠ **Read from source; the defects in Hazards were measured, and the claims about
what is *not* enforced are corroborated by scenarios asserting the absence.**
**Unchecked is the claim that these rule rather than describe.**

**Flow is scheduled per function, never globally.** ▸ **Forbids** any rule
needing whole-program reachability — inter-procedural escape, a global alias
graph, a cross-function lifetime. Section 1 below says why: flow needs types, and
types arrive by demand, so there is no moment at which "type checking is done"
for the program.

**It is not Rust's borrow checker, and reasoning by analogy to Rust will be
wrong.** The loan walk takes Rust's rule for freezing a borrow's source, and
takes it for a borrow held in a local only, by its own mechanism.
▸ The note carries "What a reader from Rust will get wrong" for exactly this.
**This is the least guessable part of the compiler**, and the principle is that
guessing is not a method here.

**Flow decides; generation replays.** Every release, count adjustment and drop
call is injected here as IR. ▸ **Settles** where an ownership bug lives — a
double release is a flow bug however it surfaces, and
[Generation](generation.md) states the same boundary from its side.

**Where a rule is unenforced, a scenario establishes the opposite.** A violation
that compiles clean is pinned deliberately. ▸ **So a scenario that starts failing
may be one a fix correctly invalidated** — the same convention
[Safety](../../../../doc/design/safety.md) uses, and for the same reason.

## 1. It is a fifth phase that is not a fifth pass

`doAnalysis` runs exactly two whole-program walks: name resolution, then type
check. Flow rides on the second. `fnDclTypeCheck` is the only caller of
`blockFlow` from outside flow's own recursion, at the close of type checking
each function's body — so it is the single entry point to the whole pass. The
loan walk (§6) is a second walk of one function's body, right after `blockFlow`
in the same call, and only of a function the gate marked or one holding an
`await` (§6, "A seam").

It is scheduled per function rather than globally because flow needs types, and
Cone infers types bottom-up by demand: there is no point at which "type checking
is done" globally before any body could be flowed.

**The gate is a delta, not a total.** `fnDclTypeCheck` records `errors` on
entry and runs flow only if the count is unchanged:

```c
int errorsOnEntry = errors;
...
if (errors != errorsOnEntry) return;
blockFlow(&fstate, (BlockNode **)&fnnode->value);
```

Because type check is demand-driven and re-entrant, a nested `fnDclTypeCheck`
captures its own baseline, so each function's gate is about that function alone.
An earlier failure elsewhere must not silence move and permission checking for
every function that follows it. Warnings never gate.

**A function that fails the gate gets nothing** — no diagnostics, and no
injected nodes. That is safe only because generation does not run when
`errors != 0`.

> `test/cases/core/core_flow_gate.cone` is the scenario that pins this. The
> delta is easy to misread as a global `errors == 0` check — trust the scenario
> over any comment that says so.

## 2. What a reader from Rust will get wrong

Put these first, because every one of them is load-bearing.

1. **The borrow checking there is covers a borrow held in a local, and only
   by freezing its source.** The loan walk ("The loan walk", below) refuses a
   source touched while a borrow of it held in a local variable — bare, or
   inside a struct, an `Option`, an array or a list the local holds — is still
   to be used: changed, moved, ended, borrowed in conflict, or, under a
   mutable borrow, read. That is for a source reached
   as `uni`, a local's own storage above all; Cone's `mut` is shared, so a
   source reached through a `&mut` or `&ro` reference or a `Rc[mut, T]` owner is
   only kept alive, and reading or writing it through another path is no
   conflict. A borrow a call returns counts as a borrow of every argument —
   `list[0usize]` keeps `list` loaned read-only while it is used — except
   from a container declaring a no-loan kind (`a.alloc(v)` keeps only the
   arena's life); a call's arguments conflict with each other where they
   touch one place, a method receiver's mutable borrow being two-phase. A
   value holding a borrow keeps its source frozen until the value's last use,
   or until it dies where its finalizer may read the borrow; and a value
   returned, or stored where it may outlive the function, may hold no loan of
   the function's own storage, whatever its type. Two copies of one `&mut`
   reach one place by two names, which is refused only where one changes the
   shape of what a borrow taken through the other is into (`loanCopied`).
   `borrowFlow`, in the
   main walk, still asks only that what is borrowed was not moved out, as a read
   does; it deactivates nothing, and records only, on the variable whose own
   storage holds the place, that it is borrowed and whether to write
   (`flowLendNote`, `VarFlowLend`), which generation asks before it lends that
   storage to a call ([generation](generation.md), "Lending a place to a call").
2. **A lifetime is a `uint16_t` block-nesting depth on the borrow expression's
   type node.** Not a constraint variable, not region inference. 0 is global, 1
   is the caller band (what a borrowed parameter points at), 2+ is a block of
   the function — 2 its top block, where a by-value parameter's own storage
   lives too, so a borrow of one never leaves the function. A borrow through a
   borrowed reference takes that reference's lifetime, not its holder's block
   ([references](../nodes/references.md)). The rule is a numeric comparison at three
   sites — a return, a store into a global or through a reference, a call that
   may store through a `&mut` argument — and covers a bare borrowed reference
   only; what a value holding one may outlive, and a variable's, the loan walk
   decides (item 3). An `if`, a `match` or a block used as a value carries the narrowest
   scope among the values it can give. A call's result carries the narrowest scope among its borrowed
   arguments whose parameter's lifetime it may hold, on a reference node `fnCallFinalizeArgs` builds for that call — or,
   where the call returns several values, on the borrowed elements of a tuple
   type it builds for it: every borrowed reference in a signature written
   without a lifetime shares one, every one written with a name shares it with
   the others of that name and with those its `where` clause orders shorter
   (`lifeCarry`, `ir/types/lifetime.h`), and the shortest is the only lifetime
   those arguments have in common. An argument whose own borrow's lifetime the
   result may not hold, but what it points at may (a struct's ''a', held by a
   method's receiver), gives the scope of the borrow it points at, where that
   has one, and else none: what a borrowed struct holds has no scope here, and
   is the loan walk's. The
   scope stays the band: two names in the caller band are told apart by the
   loan walk (item 3), never by a number. A borrow coerced to another reference type — widened to a base
   trait's reference, or turned into a virtual reference — keeps its scope on a
   copy of the target type that `iexpCoerce` gives the cast, the declared type
   being shared and unable to carry one; an owner lent as a borrowed reference
   takes there the lifetime of a borrow through it.
3. **A variable's lifetime is what it holds now, not its type's scope.** A
   local's type takes its initializer's scope, and an assignment does not
   change it; what the variable may hold at each point, on each path, is the
   loan walk's ("The loan walk", below). So a variable may hold borrows of
   different lifetimes over its life: `r = &inner` into an outer `r` is legal,
   and refused only where `r` is used after `inner` ends, or returned, or stored
   where it may outlive the function. A store into a variable's own storage is
   therefore not compared by scope number (`assignIsLocalPlace`).
4. **The main walk joins an `if`'s arms but does not iterate.** No CFG, no
   fixed point. `ifFlow` walks each arm from the state its conditions leave and
   joins them after: a variable moved on any arm that did not jump away counts
   as moved from there on, so a move in both arms compiles and a use after a
   move in one is refused. A loop body is walked once, and the state after it
   is the join of every path that leaves its body. The path walk is the other
   kind: it keeps its state per path, joins the arms of an `if` and the paths
   into a loop's head and out of a block, and walks a loop body again until its
   head stops growing — but only for a function one of its gates marked, and
   over the same block-structured IR. It is what decides a function's drops
   where a variable's state may differ by path ("Drop flags", below). **Not
   building a CFG is a deliberate design choice**, not a simplification to be
   outgrown — the block-structured IR is held to be easy enough to follow
   directly, joins and all.
5. **Ownership is not one model, and flow reads which one from the region
   ref.** One with `aliasRef` (`Rc`) is counted; one declaring `Move` (`Uni`) has a
   single owner, and a copy of a reference to it is a move; one with neither
   (a collector's shape) shares its references for nothing; `borrowRef` is a
   sentinel node, not a struct, and is a reference's default region. No region
   is known by name ([What a region is](../nodes/module.md)).
6. **Permission belongs to the reference, not the binding.**
   `let fixed = &mut target` is a writable target through an unrebindable name.
7. **`&uni` is not `&mut` with extra rules.** `uni` lacks `MayAlias`, which is
   exactly what makes a reference carrying it a move type.

## 3. State

`FlowState` is made per function by `flowStateInit`. Its fields:

| Field | Read by |
| --- | --- |
| `fnsig` | `blockFlow`, to `flowAddVar` each parameter on entering the function's main block |
| `scope` | `blockFlow`, only as `if (++fstate->scope == 2)` — the test for "this is the main block" |
| `gate` | `fnDclTypeCheck`, which runs the loan walk on a function it marks; `flowGateCount` tallies it for `-V 2` (below, "The gate") |
| `dropgate` | `fnDclTypeCheck`, which runs the path walk's drop-flag client on a function it marks ("Drop flags", below) |
| `jumped` | `ifFlow`, from `blockFlow`: every path through the arm just walked jumped away (a `return`, or a `break` or `continue` that handed its state to its loop), so it takes no part in the join; and `blockFlow` of a loop, whose body's end is then not reached |
| `inflight`, `inflightcnt` | the gate's `flowGateUse`, from `nameuseFlow` and `nameuseFlowBorrowed` |
| `inflightkeep` | `flowGateOperandsKeep`, at the start of `fnCallFlow`, `typeLitFlow`, `arrayLitFlow` and a value tuple's walk: set by `flowGateOperandNext` for an operand whose value may carry a borrow, so its operands' lends stay waiting for the call or literal around it |
| `awaits` | `fnDclTypeCheck`: each `await` the walk met, so the function is walked for loans and drop flags, and each seam the walk accepted is split or reported not built (§6, "A seam") |
| `intrinsic` | `flowRefuseMoveThrough`: the function carries `DclIntrinsic` (set by `fnDclTypeCheck`), so a move out through a raw pointer is let through — `mem.readRaw`'s fallback body `{*p}` ("Only a sole owner may be moved out of", below) |

### The gate

The walk also records whether the function holds a borrow in a way that only a
walk following each path could check. `fnDclTypeCheck` reads it: a function it
marks, and in which `blockFlow` reported no error, is walked again by the loan
walk (below); any other is not, which is what keeps the cost of freezing off
code that holds no borrow. On a GPU target every function is walked, for the
checks no trigger stands for ("GPU targets", below). `FlowState.gate` gathers
one bit per trigger:

| Bit | Set by | When |
| --- | --- | --- |
| `FlowGateHolder` | `varDclFlow`, `assignFlow`, `swapFlow` | a local declared, or a place assigned or swapped, whose type carries a borrow (a local assigned by name is not asked again: its declaration was). The temporary an operator changing its operand in place borrows it through (`x += 1`, `v <- (a, b)`; named `tempName`) is not asked: it is the operator's, as a method's receiver is, and the loan walk holds nothing in it |
| `FlowGateResult` | `blockFlow` | a `return`, `break` or block end hands out a value carrying a borrow, a bare borrowed reference too: its scope number does not follow a borrow through a variable, a value holding it, or a call's by-value argument |
| `FlowGateStore` | `fnCallFlow` | a call with a `&mut X` argument, `X` carrying a borrow, or a struct argument holding such a writable borrow (`itypeWritableBorrowDepth`), beside another argument carrying one; or beside none, where an argument hands over a writable borrow of a type that can hold a borrow of itself (`itypeHandsSelfBorrow`); or a struct, tuple or array literal (a closure's) of two values that may hold borrows, one of them a way to store (`flowGateJoinAsk`, from `typeLitFlow`, the value tuple and `arrayLitFlow`); or any call with arguments to a signature bounding a lifetime by `'static` (`FnSigNode.lifestatic`: a type parameter's `T + 'static`, a parameter `&<Trait + 'static`), whose arguments' loans `pwStaticArgs` checks though no type of them shows it, asked only once the parser has read a `'static` bound (`lifeStaticBoundSeen`) |
| `FlowGateInCall` | `nameuseFlow`, `nameuseFlowBorrowed`, `assignFlow` and `swapFlow` (`flowGateStoredAsk`) | a variable named, or stored over (`l = v`, `l.f = v`, `a[i] = v`, an element of a tuple of targets; a store reads nothing of its root), while a borrow of it is waiting: one made by an earlier operand of the same call, struct or array literal or value tuple (`v.add(v.len())`, `v[0].push({v = w; 1})`), or the receiver's borrow that the temporary of a `<-` with several entries keeps to its block's end (`v[0] <- 1, take(v)`; `VarDclNode.keepsborrow`, which `varDclFlow` pushes and `blockFlow` pops), the borrow made inside an operand that is itself a call or literal whose value may carry it included (`both(s.view(), &mut s)`); `&uni s[i]` and `&s[a..=b]` on a slice are an index applied to a borrow of the slice (`borrowRefIndexDispatches`), so an operand that is an index is asked as that borrow (`flowGateOperandAsk`) |
| `FlowGateBoxed` | `flowLoadValue` | a value whose type carries a borrow converted to an owning virtual reference (`Uni[Trait]` from a `Uni[H]`), whose loans the loan walk checks are global (section 6, "Named lifetimes") |
| `FlowGateShape` | `fnCallFlow` (`flowGateShape`, `flowGateShapeAsk`) | a method call returning a borrow, on a receiver of a type that may change shape (`ShapeChanging`, or a loaned type whatever answer `shapeinf` already holds: whether anything has asked by then follows check order, so whether it does change shape is the walk's to say), reached through a reference, a field of `self` or a global rather than a plain local's own place. A borrow that never reaches a variable (`out.append(x.view())`, `two(l[0], bump(m))`) is otherwise no trigger at all, and a call made beside it could reshape what it lends. Asked even once another bit is set, for the bit also says the callees' bodies are to be checked before the walk (`shapeDemandCallees`). Also any call lent a borrow of what an owner points at (`run(&mut *t.task)`, `t.task.run()`), the owner one others may write by (`MayAliasWrite`) of a type some `var` global reaches (`flowGateGlobalOwner`): the global may be another way to the owner, and no argument shows it. A library's private global is no global of this compile, so the callee is asked too: the include file's `@reshapes` keys, for a callee that may run a function recording one of the owner's type (`shapeCallRunsRecord`); a callee that is no named function (a function value, a virtual method) may be any function, so any recorded key of the owner's type asks it (`shapeRecordKeyKnown`), and the walk gives a loan lent by a caller the same answer (`loanShapeRecordView`, asked of a call that is no named function), so the include file refuses what the source does, no more and no fewer. A receiver that is a `var` global's own place is no plain local, and a container some `var` global reaches may be what a reference points at: the borrow is asked of every call, so any call after it is a trigger (`FlowState.shapeglobal`); whether the call is refused is the inference's. Also a reference narrowed from an enum to one of its variants through a path others share (`flowGateNarrow`), and a store into a struct-typed place (one named through an alias or an import included) that is no local named whole, in a function that has already lent such a borrow (`flowGateShapeStore`). Also a compound assignment whose place a call lent or an owner points at, with a right side that does more than read (`assignFlow`, `flowGateCompound`): its temporary is declared by no holder trigger, so `l[i] += grow(&mut l)` on a local list would otherwise be walked for nothing. "Does more than read" is anything but names, literals, places and the built-in operators on them, so a call or a store written there. Also a place a call lent or an owner points at, indexed by something that does more than read (`flowGateIndex`, from `fnCallArrIndexFlow`, `assignFlowLvalReads` and `borrowFlowPlace`) |
| `FlowGateShape` | `fnCallFlow` (`flowGateLent`, `flowGateLentCall`) | a call lent what an owning reference points at (`run(&mut *t.task, &mut s)`, `t.task.run(&mut s)`: the borrow written or the owner lent, also inside a struct, tuple or array literal, a field or element of one, or the arguments of a call whose value carries a borrow), where others may reach the way to that owner (it is reached through a borrow, a pointer or an owner others share, so a local that is the owner or holds it by value or by unique owners is none), beside a way to write an owner of that type (`reshapeReach` asked of the nearest owner, the one `Place.ownertype` keeps): another argument that reaches one, or, with the lent argument alone, what it points at leading back to one (`run(&mut *t.task)`, `t.task.run()`), unless the owner is unique and the value reaches such owners only below itself (`reshapeOwnerAbove`) or the lent argument is a virtual call's receiver, which the walk does not ask. A call handing on another call's borrow is asked too of every unique owner the inner call's arguments reach behind a borrow (`run(first(a), b)`). An intrinsic, an `init` and a `+ ShapeKeeping` call are asked nothing |
| `FlowGateShape` | `fnCallFlow`, `typeLitFlow`, `arrayLitFlow` and the value tuple (`flowGateHeld`, `flowGateHeldAsk`) | an operand holding a borrow no variable names, and so none a holder trigger sees: one a call returned (`fwd(&*o)`, `(*o).view()`), or one made in place into what an owner points at where another name may reach the way to that owner (`&*(*s).o`; `flowGateLendOwner`) -- each also through casts, reads, reborrows, fields, elements and literals (`(&*(*s).o, 1).0`, `[fwd(&*o)][0]`: `flowGateCallMade`); not a value holding only `'static` borrows -- held while a later operand does more than read (`two(fwd(&*o), {*o2 = n; 0})`, `two(&*(*s).o, {(*s2).o = x; 0})`); or, for one a call returned, held by a call that is handed beside it another argument that is a way to write (`flowGateHandsWrite`: a writable reference or pointer, a virtual reference, a value holding a borrow, or one reaching an owner), or where a `var` global may be a way to free it (`flowGateGlobalMayFree`: one reaches what the inner call's reference arguments point at, or the inner call was handed no reference). Whether the call itself frees a borrow made in place is `flowGateLent`'s to ask, in the row above. It asks nothing of the callee's shape: whether the borrow's source can be freed is the loan walk's to say. The `let` form of each is a holder, and walked for that |
| `FlowGateShape` | `fnCallFlow` (`flowGateGlobalHanded`; asked in the walk by `pwGlobalHanded`) | a call of another module's function handed a borrow of a `var` global that is not that module's, of a type some `var` global reaches: the borrow written by the global's name (`rlib.caller(&gnames, &w)`, `&gl.items`, `&store[String].cur`: `flowGateGlobalPlace`), or a reference variable the reader declared (`let r = &gnames; rlib.caller(r, &w)`). At the gate any such variable of a borrow-reference type that may reach a global triggers the walk; in the walk the variable counts only when its loan set holds a loan of a `var` global of a module other than the callee's (`loanSetMutGlobalOutside`). The callee's body was checked without this module's globals, so it could not know that what it was lent may be one. The call is asked `reshapeCallWritesGlobalByName` (mode `SiModeOutN`, section "A change through another name"): refused, 1425 for a sum referent and 1339 otherwise, when it writes by name or calls code it cannot see; an include-file function, which has no body (`!siVisible`), is unseen code, so `rlib.caller(&gnames, &w)` is refused. Only a call also handed something callable is asked (`flowGateCallableType`, since lane 1504): a function value or closure (`&fn`, `&<fn`, a closure literal or a reference to its hidden struct) or a virtual reference, found down references only, not in a struct's fields; a call handed none (`gl.items.push(x)`, `gl.items[i]`, `rlib.peek(&gnames)`) is not asked, because it reaches only what its own body shows, so ordinary code is not refused. Known limit, closed by row 1160: unseen code the callee reaches through function references it holds (an allocator region's function, the panic hook, a callback in a struct field) is not asked. Not followed: a borrow reaching the call through a parameter, a field or a call result, not a reader's own local variable. A local, or a global of the callee's own module, is no trigger |
| `FlowGateStatic` | `typeLitFlow` (`flowGateStatic`, `flowGateStaticAsk`) | a struct or variant literal giving a value carrying a borrow to a field whose type holds borrows but only `'static` ones, whose loans the loan walk checks are global (`pwStaticOnly`, section 6, "Named lifetimes"): `stash(H(&v))` holds nothing in a local, returns nothing, and is otherwise no trigger |

"Carries a borrow" is `itypeCarriesBorrow`: the type is a borrowed reference, or
an owning reference, pointer, array, tuple or struct (an enum's variants
included) reaching one. A borrowed reference to a function is not one: a
function is never a local, so its borrow is global and loans nothing. A struct's answer is remembered on it
(`StructNode.carriesborrow`), because asking afresh at every variable cost flow
10–20% ([Performance](../compiler/performance.md), "Measuring it"). A parameter
is not a trigger: what a caller lent is frozen by the caller, and a store into
one, or through one, is a place assigned.

**The module's globals are checked before a function's flow.** The gate and the
loan walk ask whether a `var` global is another way to what a borrow points into
(`reshapeGlobalsReach`, `reshapeMutGlobalsReach`) of the globals noted so far,
so `fnDclTypeCheck` first has `modDemandGlobals` check every global of the
function's module, and every `static` of its structs that are not generic, not
yet checked. The answer is then the same wherever in the module a global is
written. A global whose own type's layout is what is checking the function is
noted early (`reshapeNoteUnderWay`), which is how a method of the global's own
type is asked about that global. What a demanded declaration reports is its own
and does not stop the function's flow. The demand is only for a function of the
module the driver is checking, and not inside a layout in flight (a declaration
checked there would meet a half-laid-out type): a function of an imported
module, an imported module's generic instantiated here included, does not see
this module's globals. A function's own `static`, and the globals of a generic
module's instance, are noted when they are made.

For `FlowGateInCall`, each operand that is a borrow (`BorrowTag` or
`ArrayBorrowTag`, through casts), or an owner lent by a recast to a borrowed
reference of its kind (`flowGateIsOwnedLent`, the recast `pwOwnedLent` reads:
`both(a, a)` for `a` a `Uni[R]` or a `Uni[App]`, and a lent receiver), pushes
the variable at the root of its place onto `inflight` once it is walked, and
the call or literal pops back to where it started -- unless it is itself an
operand whose value may carry a borrow (`flowGateOperandNext`, a call, struct or
array literal or value tuple, or a field, element, dereference or reborrow of
one, as `(&*o, 1).0` and `[&s][0]` are, whose type is not one `flowGateCarriesNone`
dismisses: `FlowState.inflightkeep`, read by `flowGateOperandsKeep`), when what
its own operands lent stays waiting for the call or literal around it: in
`both(s.view(), &mut s)` the receiver `view` borrowed waits for `both`, and
`&mut s` names it. `both(len(s.view()), &mut s)` passes a number, and `len`'s
lends end with it. A lend the compiler makes
must trigger it exactly as a written borrow does: a function holding no other
borrow is otherwise never walked, and its conflicts pass unseen. A name use checks the list only when it is not empty, so a function
with nothing waiting pays one test per name use. More than `FlowInflightMax`
waiting at once gates the function.

Each trigger costs O(1) per node, and must cost almost nothing where it does
not fire, since it is asked of every function. So each is an inline test in
`ir/flowgate.h` (included at the end of `ir.h`, after the node headers it reads)
that looks through one name use to the declaration and dismisses a number, void,
a struct already known to carry nothing, a call whose arguments are neither
references nor structs that may carry one, an operand that is not a borrow;
only then is the question asked out
of line in `flow.c`. Asked through calls that resolved each type first, the same
triggers cost flow 25–30% on code holding no borrow; inline, about 4%. An
ordinary compile stops asking once any bit is set; `-V 2` asks every trigger to
the end, so that it can count each, and prints
`Flow gate: G of N functions (holder …, result …, store …, in-call …, boxed …, shape …, static …)`
(`flowGatePrint`). The loan walk holds loans in every local whose type carries
a borrow, which the holder trigger is for; puts what a call may store through
a `&mut X` argument, or a struct holding one, into the local it reaches, the
store trigger's; checks
a call's arguments against each other, the in-call trigger's; checks what
a function returns, the result trigger's; checks what a value made an
owning virtual reference holds, the boxed trigger's; and checks what a
`'static` field is given, the static trigger's.

**Flow computes no lifetimes of its own.** `VarDclNode.scope` is set during name
resolution; `RefNode.scope` during type check by `borrowTypeCheck`, by
`borrowMutRef` and `borrowAuto` for a borrow the compiler injects, each from
`iexpGetLvalInfo`, and by `fnCallArrIndex`, `fnCallFinalizeArgs`, `iexpCoerce`,
`ifTypeCheck`, `blockTypeCheck` and `varDclTypeCheck` (a parameter's caller
band, a local's initializer's) for a type derived from one. Flow only compares
them.

The live state is on the declarations, in `VarDclNode.flowtempflags`:

| Flag | Set by | Cleared by |
| --- | --- | --- |
| `VarInitialized` | `varDclFlow`, `assignlvalrtype`; pre-set at parse for globals, fields and parameters | only round a module's `init`: `modInitFlowBegin` clears it on each global of the module without a value, and `modInitFlowEnd` puts every such global's flags back |
| `VarMoved` | `flowHandleMove` | `assignlvalrtype` on reassignment |
| `VarHollow`, with the moves that did it in `VarDclNode.hollowed` (and in `hollowall`, every one in the function) | `flowHandleMove`, for a move out through a local sole owner | `assignlvalrtype` on reassignment |
| `VarDropFlag` | the drop-flag client (`dropWalkEnd`), for a variable whose state differs by path at a release | never: generation reads it |

**They are the state along the path being walked, in source order.** Every
change goes through `flowVarSetFlags`, which logs the old flags while an `if` or
a loop is being walked, for a variable declared outside its innermost
conditional part (`VarDclNode.flowdepth`, below `flowDepth`); `ifFlow` walks
each arm from the state its conditions leave, takes what each arm that did not
jump away changed (`flowVarPathTake`), rolls it back, and joins them
(`flowVarJoin`): each flag any of them set is set, an arm that did not change a
variable contributing what it had at the fork, and a missing `else` is an arm.
A flag set means "on some path": a variable moved on one arm may not be used
after the `if`, and one given a value on one arm is taken as given one, for its
use.

**What ends a path.** A `return`, a `break` and a `continue` each end the path
they finish: an arm ending in one, or in an `if` or a block every path through
which does (`FlowState.jumped`), takes no part in the join after its `if`, so a
value moved on it is not moved for the code after the `if`. A `return` leaves
the function. A `break` or `continue` goes to the loop it names, the innermost
or a labelled one: `blockFlow` opens a frame for each loop it walks
(`flowLoopBegin`, the log's position at the loop's start), and each jump to it
takes what its path wrote since then (`flowLoopJump`, the breaks and the
continues apart). Inside a loop a store that leaves a variable's flags as they
were is logged too (`flowVarSetFlags`), so that a path's record says what it
wrote, not only what it changed. Where the loop's body ends, `flowLoopEnd` rolls
back to the start and makes the state after the loop. Only a `break` leaves a
loop, and the walk met each one in the first pass only; in a later pass the path
to it starts from the head, whose state joins the loop's entry, each `continue`
and the body's end when it is reached. So the head's state is joined first, and
then the breaks over it: for each variable, the join of what each break's path
left it, or the head's where that path wrote nothing. A `while`'s condition, the
`break` at the top of its body, writes nothing, so what a `continue` moved is
moved after the loop; a `break` reached only after the pass gave the value a new
one finds it there. So a value moved before a `break` is moved after the loop,
also after an inner loop it leaves, and one moved before a `continue` is moved
after the loop unless every path to every `break` gives it a new value first. A
loop no `break` leaves keeps the state as it stands: no path reaches the code
after it. A jump whose loop no frame holds (its target failed to resolve) stays
on its path and is joined. A loop body is walked once, so what a later pass
sees inside it — a value declared before the loop, moved on a path that reached
the head again — is not here: the path walk's, which every such move gates
(`flowDropNote`: it is deeper than the variable's declaration). And whether a
variable holds its value at each of its releases is not decided here where that
may differ by path ("Drop flags").

A file-static variable stack (`gVarFlowStackp`) records which declarations are
in scope. It is global mutable state, safe only because flow never runs
re-entrantly — it never descends into a callee. `VarFlowInfo.flags` is dead.

## 4. Moves and counting

**Move-ness is a type property: the built-in trait `Move`, which the type
declares or the compiler grants** ([struct](../nodes/struct.md), "Move and
Copy"). Flow never looks at the trait: `iexpIsMove` is `vtype`'s `MoveType`
flag and nothing else — except for a tuple type, which has no declaration to
carry a flag, so `itypeIsMove` asks its elements and answers yes if any of them
does. A type acquires it from `is Move`, a finalizer, a move-typed field or
array element, a move-typed tuple element, and — for references —
`refAdoptInfections`: **a reference is a move type when its permission lacks
`MayAlias` or its region ref is itself a move type**, which a region ref is by
declaring `is Move`, as `Uni` does. That sentence is why an `Rc[T]` moves while
an `Rc[mut, T]` copies, on the same region, and why a reference into a region ref
declaring neither `Move` nor `aliasRef` copies freely under any aliasable
permission.

A tuple literal has no storage of its own, so `flowHandleMove` on one
deactivates the source of each element that is itself a move value and leaves
a copyable element's alone; it is the `VTupleTag` arm beside the index and
dereference arms that walk inwards to the variable.

**Nothing moves out of an element of an array.** The index arm refuses a
move-typed element whose array is a variable, a parameter or a temporary
(`a[0]`, `make()[1]`, `grid[1][0]`, an array literal's element), or the array a
local or temporary sole owner points at (`s[0]` and `(*s)[0]` for `s` a `Uni`,
also by a variable index) with `ErrorMoveElem`, at the move: the array would be
left with a hole in it, and the elements that stayed would never be finalized
(a sole owner's hollow death frees without finalizing). The refused move
deactivates nothing, so the array stays usable. An array reached through a
field, a dereference or another element is refused by the arm that walks it
(`ErrorMoveField`, `ErrorMoveOut`, or this one at the inner element). An element
reached through a borrow is an indexed element too, which the collection still
holds (Rust's "cannot move out of index"): an element of a slice or of an array a
borrow points at (the index arm), and the place a type's `[]` lends, `l[0]` of a
`List[String]` (the dereference arm, on the `FlagIndexPlace` dereference type
check puts round the `[]` call: [fncall](../nodes/fncall.md), "An index through a
type's `[]` is a place"), are refused with `ErrorMoveElem` by
`flowRefuseMoveIndexed`, whose message names `&x[i]`, a swap and `remove`. An
element read straight through a shared owning reference is refused by the rules
below.

**Nothing moves out of a field.** The walk's field arm walks no further: a
move-typed value that is a field — of a struct or a tuple, wherever the struct
is — or that is reached through one (`*b.r`, what an owning field points at;
`row.hs[0]`, an element of an array field) is refused (`ErrorMoveField`,
`flowRefuseMoveField`), at the move, before any question of who owns it. The
struct would be left with a hole in it: usable neither whole nor field by field,
and with no answer to what its death finalizes. The refused move deactivates
nothing. Swap and left-assignment take a value out of a field, and moving the
whole struct takes every field with it, which is what a field list, `x.(a, b)`,
does: it moves the whole value into a `DestructNode`, whose operand is moved as a
call's argument is (`flowLoadValue`, then `flowHandleMoveOrCopy`), so the struct is
never left with a hole and the node needs no walk of its own for the fields. A
copy-typed field is never walked, so it reads out freely.

The one exception is a variant's only field (all of a variant declared as a type,
which a binding reads through the hidden local castBindProject declares), read
through a match's binding whose matched value sits in a variable of the match's own (`_`: the value a
`match f()` holds, the one an arm of a `match` on a place takes from it, the Option
an `each` over a cursor holds), where the variant declares no `final` and has no field but that
one (`flowTakesSoleField`). The field is then the whole of the matched value
under another name, so the move is the move of the binding, which moves the
matched value (`flowMatchBound`): nothing is left with a hole, the matched
value's drop flag says it no longer holds its payload, and the value cannot be
used or taken again (`ErrorMove`). A variant with two fields, or a finalizer of
its own, is refused as before.

That payload moves even when it is not a move type, if it has a death of its
own (a counted reference, or a value holding one: `flowIsSolePayloadTake`, asked
by `flowHandleMoveOrCopy`). Nothing names the matched value's variable but the
pattern, and the pattern reads the payload once, so the read is the last of it:
the binding takes the arm's holder whole instead of gaining a holder of the
counted reference that the matched value's own release would then give back. An
arm on a place copies it into its own holder first, as an initializer copies a
place (a counted local or parameter dead after the match is a last-use move
there, "Candidates for a last use"); so a match on an owned parameter, a dead
local or a call's result counts nothing, and one on a field, or on a local read
again afterwards, counts the one holder the copy into the arm is.

**Only a sole owner may be moved out of.** The same inward walk refuses four
more sources. A global has no scope in which a deactivated state could be recovered.
A place reached through a **borrowed reference** — a dereference of one, or an
element read straight through one, as a slice's element is (not a borrow of
one, `&uni s[i]` or `&uni s[a..<b]`, which makes a new reference and moves nothing
out) — belongs
to whatever was borrowed, which releases or finalizes it at the end of its own
scope, so a move out of it would make a second owner (`ErrorMoveOut`). The
borrow's permission does not matter: a `&uni` is the only path to its value
while it lives, and still does not own it. A place reached the same way through
a **shared owning reference** — one that is not a move type, so may be aliased:
`Rc[mut, T]`, `Rc[imm, T]`, `Rc[ro, T]`, `Rc[mut1, T]`, single or virtual — is one of possibly
many holders of the value, and the others still point at it after the move, so
it is refused the same way (`ErrorMoveOut`, `flowIsSharedOwner`). A place
reached through a **raw pointer** — `*p`, an element `p[i]`, what a pointer to
an owning reference points at (`*p` of a `*Uni[T]`), and a field list
`(*p).(a)`, which moves `*p` whole — owns nothing either: whatever holds the
place (a variable the pointer was made from, a collection's slot) still
finalizes it, so the value would be finalized twice (`ErrorMoveRawPtr`,
`flowRefuseMoveThrough`, which names `mem.readRaw(p)`). That intrinsic moves a
value out of raw memory for good, leaving the place holding nothing, and its
fallback body `{*p}` is the one move through a pointer let through: the walk of
a function carrying `DclIntrinsic` (`FlowState.intrinsic`, set by
`fnDclTypeCheck`) is not refused, and only core may declare one. Whether the
place still held a value, or is read out twice, is not flow's to know: raw
pointers belong to `trust`, which is not built. A **sole**
owning reference — any `Uni`, and `Rc[uni, T]` (what `Rc` means) — is not
refused, and moving out through one held in a local variable **hollows** the
variable, below. Copy values are never
walked, so they read out through a borrow, a shared owner or a raw pointer
freely, and swap and left-assignment take a move value out of a borrow or a
shared owner because they leave it holding one.

The walk has two entries. `flowHandleMove` is the one `flowHandleMoveOrCopy`
takes, for a value going to a new holder, and it deactivates the source.
`flowResultMove` is `blockFlow`'s, for the value a `return` hands the caller:
it refuses the same sources but deactivates nothing, because a local handed
back is exempted from the scope's release by `flowScopeDealias` instead. A
block or an `if` used as a value has no source of its own either, so the walk
goes on into what it hands back — a block's final expression and the value of
each `break` that leaves it (not a loop's final expression, which loops back),
each branch of an `if` — checking every one of those values. Through
`flowHandleMove` it deactivates every variable any one of them moves out of,
and marks each name use a value leaves by (`FlagMoveOut`): `let y = {a}`,
`if c {a} else {a}` and a loop whose only exits all `break a` leave their
source moved on every path, exactly as `let y = a` does, so it is finalized
once, by the new holder. A variable moved out of by only some of them is a
conditional move: it may not be used again, and whether its scope's end
releases it is its drop flag's to say, cleared where the value left — the
function's drops go to the path walk (`dropgate`). A function handing back a
block or an `if` — by `return`, or as its body's value — moves what each of its
values hands back the same way (`blockResultMove`). An expression statement
never reaches `flowHandleMove`, so a block whose value is thrown away moves
nothing.

**Whether a value moves is asked of its sources too** (`flowValueMoves`), not
only of its type. A change of permission is a subtype step with no node of its
own: a `Rc[uni, T]` wanted as `Rc[mut, T]` is the same name use, still typed
`uni`, and moves. A recast of it, to the value type's enrichment base or a
trait, is typed as wanted, a counted copy, and so is a block or an `if` handing
it back. An `if` that infers an enum from its arms leaves each arm block typed
as its variant, which may copy where the enum moves. So `flowHandleMoveOrCopy`,
`flowMoveExit`, `flowResultMove`, `blockResultMove`, `blockResultCount` and the
scope's exemption (`flowIsScopeResult`) ask `flowValueMoves`, which says yes
where the node's type is a move type; where it recasts, as another owning
reference type, an owning reference that moves; or where a block or `if` can
hand back such a value, or one recast to a move type. The arms whose values
copy are counted as copies and the arm that moves is not, so either way the new
holder holds one count.

**A copy handed out of a scope is a new holder.** A copy-typed value holding a
counted reference that a scope hands out — a `return`'s, a block's value that
is used, a `break`'s — is counted as a copy into a variable is
(`blockResultCount`, which injects the `RefCountNode`), unless it is a variable
of that scope handed over whole (`flowScopeHandsBack`, the same
`flowIsScopeResult` match `flowScopeDealias` exempts by), whose holder goes to
the receiver as it is. Anything else it can be read from is still held where it
was after the scope ends: a field or an element of a local, which the scope's
release then releases with the local; a value read through a borrow (a field of
a borrowed `self`); a variable of an enclosing scope (`let y = {r}`); a
global; an assignment's target (`{b = make()}`, `flowIsKeptRead`). A tuple
literal handed back is counted element by element (`return h.r, 3`). A
temporary is not an lvalue and hands over the holder it was born
with. The copy's receiver counts nothing more: a block, an `if` or a call is
no lvalue to `flowHandleMoveOrCopy`.

**A move out through a sole owner.** When the inward walk reaches a local
variable holding an owning reference through that reference — `*b`, `**b`
(through an owning reference that is `b`'s value) —
the value leaves the allocation, but the variable still
owns the allocation, whose memory must go back (`flowOwningLocal`). Such a move
**hollows** the variable rather than moving it: `VarHollow` is set and the
move's outermost node, the expression naming what moved (`top` in
`flowMoveSource`), is added to `VarDclNode.hollowed`. A hollowed variable is
refused for any further use as a moved one is (`nameuseFlow`), and where it is
released — its scope's exits, or a reassignment — it is released **hollow**
(`HollowNode`): generation walks each recorded move inwards to the variable to
learn what left, and frees the memory without finalizing it
(`genlHollowRelease`; [Generation](generation.md), "The allocation header"). No
field is ever on the chain: `b.inner`, a field through the injected
dereference, is refused as a field, and no element: `s[0]`, an element of the
array a sole owner points at, is refused as an element (`ErrorMoveElem`).

The owner's name use in the move is marked (`FlagHollowOut`), so that a
variable hollowed on only some paths — in a branch, or by only some of the
values a block or an `if` hands back — has a drop flag saying which: released
hollow where it was hollowed, whole where it was not. A variable moved whole
by the same move as well is left to that move (`MoveParts.wholes`).

**A recast is its operand.** Type check hands a value between an enrichment and
its base, in either direction, wrapped in a `CastTag` with no `FlagConvert`: the
two share one representation, so nothing is converted. Every walk here that
looks for the variable behind a value looks through that node to its `exp` —
`flowHandleMove` (the source to deactivate), `flowIsLvalRead` (a recast of an
lvalue still has a holder behind it) and `flowIsScopeResult` (a local returned
as its enrichment or base is still the scope's result). Missing any one of them
leaves one value under two names: finalized or freed twice, or counted once for
two holders. A converting cast (`FlagConvert`) makes a new value and is not
looked through, but for one: **a conversion into an owning virtual reference
carries its operand's owner** (`Uni[App]` from a `Uni[Spinner]`), adding a vtable
to the one owner, so these walks, and `blockResultMove` and the path walk's
`pwValue`, look through it as through a recast (`flowCastCarries`).

`flowMoveSource` (so `flowHandleMove`) stops at a recast whose operand is a number
or a raw pointer (`usize as *T as &uni T`, `*T as &uni T`): the operand is a plain
value that is copied, and the one-holder claim begins at the cast, so a global
`usize` is not "moved out of" and a local one is still readable. Only that walk
stops; the other `flowCastCarries` callers (`flowIsLvalRead`, the counts, the path
walk's `pwValue`) look through such a cast as before, and reach a plain value there,
which is neither counted, moved nor released.

**A match's binding is the matched value.** `case let Circle(c)` desugars to a
variable initialized with the matched value converted to its variant (a
`CastTag` carrying `FlagMatchBind`), and the matched value is held in a variable
of its own: the match's, for a value that is not a place or a match with a bound
guard, or the arm's, which the arm declares first and initializes from the place
it tests, copying or moving it (so a match on a place takes nothing in an arm that
does not bind). The binding is that value under the variant's name, not
a second value: `flowMatchBound` answers the matched value's name for it, and
the walks treat the two as one. `flowScopeDealias` never releases the binding,
since the matched value's variable releases it, as the enum, whichever arm ran;
`flowHandleMove` on the binding deactivates the matched value too, and the
binding's name use is what is marked, the flag being the matched value's
variable's (`flowDropOwner`), so a binding moved on one arm leaves the matched
value to be finalized when another arm runs; and `flowIsScopeResult` exempts
the matched value when the binding is handed back. A binding by value (a
variant struct of a matched enum, `flowMatchInPlace`) is the matched value's
own storage: generation gives it the matched value's variable's slot
(`genlLocalVar`), read through the variant's layout, so a swap with it or a
store over it, or over a part of it, changes the value the matched value's
variable releases, and the store releases what it replaces as any store does
(`assignlvalrtype`). A store over the whole binding is a store over the matched
value's variable for the main walk (it holds a value again, as a moved plain
local does once assigned) and for the path walk (`pwStore` records the store on
that variable, so whether the old value is released follows its state on each
path and its drop flag, and generation tests and sets that flag, `genlStoreTo`).
A binding by reference holds a copy of the matched
reference, and a store over it releases nothing. A guard's binding
(`case let Circle(c) if g`) is a second binding of the same value, and owns
nothing either. The arm's `c` is bound again from the matched value as the same variant
without testing it, so a guard that changes the variant through another writable path
(`if retype(q)`, `if { *q = Num(..); true }`) leaves the arm's `c` into a variant the
value no longer holds, with no use of the guard's own binding after the guard to fire the
variant check (`ErrorVariantReshape`). `pwGuardArm` (called by `pwIf` before the condition
is walked) marks the guard's binding (`PathVar.guardlive`) when the arm declares a binding
of the same name and a later statement of the arm uses it; `pwBlock` then uses that binding
as the guard's block ends, so the change in the guard is met as the same change in the
arm's first statement is. A guard that only reads, or a changing guard whose arm never uses
its binding (nothing in the arm reads the old variant), is not touched. A closure in the
arm that captures the binding is a use of it: type check has made the capture a borrow of
the binding written into the closure's construction, which the scan (`siVisit`) reaches as
it does any borrow in the arm (a closure named, or handed straight to a call; both pinned
by the guard test). A `List` reshape in a guard is the List's own check (1339), unchanged.
The match's own variable
(`_`) is named by one name use that every pattern and binding shares (an arm's own
by the one binding that reads it), so no
move of it is marked: a binding's initializer that moves it (a `&uni`
narrowed) deactivates it as before, and no drop flag follows it.

**The count counts holders.** From the ownership work:

- `Rc[mut, Pt](2)` creates the object *and* the first reference. Born at 1.
- `let a = Rc[mut, Pt](2)` adds no holder — the temporary hands over the reference it
  was born with. Still 1.
- `let b = a` adds one — `a` keeps its reference, `b` gets another. Now 2.
- A tuple is one holder of each counted reference it carries. `let t = pair()`
  adds nothing (a temporary again); `a, b = t` and `let u = t` add one per Rc
  element, and `t` releases each at scope exit.
- A struct, an enum, a tuple or an array is one holder of each counted
  reference its death releases (`flowHeldCounted`), however deep (the walk keeps
  as many structs on its path as the nesting needs): a struct's drop releases what
  its fields own, an enum's what its variant's fields own,
  and a tuple or an array dies element by element. So `let s2 = s` over a
  struct with a `Rc[mut, T]` field adds one, `let o2 = o` over an
  `Option[Rc[mut, T]]` adds one through the variant the tag picks, and a copy of
  an array of them adds one per element.
- A tuple literal holds its elements' values, each moved or copied into it on
  its own, as a struct literal's fields are: `(r, 5)` over a counted variable
  `r` adds one.
- An assignment's value is what it stored, and its target keeps it:
  `a = b = Rc[mut, Pt](2)` adds one for `a`, `b` holding the first.

`flowHandleMoveOrCopy` is the whole decision:

```c
if (*nodep is a tuple literal)   each element, as below;
else if (flowValueMoves(*nodep)) flowHandleMove(*nodep);      // deactivate source
else if (flowIsKeptRead(*nodep)) flowInjectRefCount(nodep);   // +1
```

`flowIsKeptRead` asks "does a place still hold this expression's value once it
is read?" — `flowIsLvalRead`'s question, true for a name use, deref, index and
field access, and for a recast of any of them, and true besides for an
assignment, but for one to `_`; false for a temporary. Counting a temporary
would add a holder that never existed, and the allocation would never reach
zero; not counting a kept value leaves two holders on one count, and the
second release frees it again.

It is called from exactly seven places — `varDclFlow` (the initializer),
`assignSingleFlow` (the rval), `assignMultRetFlow` (the one rval a
destructuring takes apart), `fnCallFlow` (per argument), `allocateFlow` (the
allocated value), `typeLitFlow` (per field) and `arrayLitFlow` (per element in
the list form). Every holder is counted one at a time: an array's contents
repeating a value copy the expression into each element, so each copy is one
more holder, and the fill form holds only a constant. Past 16 copies the second
stands for every later element and is generated in a loop, so the holder
injected around it is added once per pass.

**The last read of a counted local is a move.** Five of those seven places
(`varDclFlow`, `assignSingleFlow`, `fnCallFlow`, `allocateFlow`, `typeLitFlow`)
call `flowHandleMoveOrCopyLast`, which does what `flowHandleMoveOrCopy` does and
also marks the `RefCountNode` it injected for a *candidate* (`RefCountNode.cand`
= `RefCandOpen`, and `dropgate` set so that the path walk runs). A candidate is a
bare name use of a whole local or parameter that is not a move type, is
tracked for drops (`flowDropTracked`) and has something to do as it dies
(`itypeNeedsFinal`), and that is not a tuple, a global, a static, a match's
variable or a match's binding; the other two places, and every read that is not
a bare name use (a field, an element, a deref, a recast), stay copies. The main
walk cannot tell whether the read is the variable's last: the path walk decides
("The loan walk", "Candidates for a last use"). A candidate it confirms loses its
`RefCountNode` (so no holder is added) and its name use is marked `FlagMoveOut`
(so the variable is not released at its scope's end on that path, and a drop flag
says where the paths differ), exactly as a conditional `uni` move is; one it does
not confirm stays the counted copy. The only thing a program can see is that a
value reaches count zero earlier than the variable's scope ends.

**Decrements are never reference-count nodes.** They come from generation: walking a
`dealias` list at scope exit, and `genlStore` releasing an lval's previous value
unless `FlagFirstAssign` (or `FlagPartNoPrior`) says there was none, and a value's
death releasing the owners it holds. Each goes through `genlReleaseOwning`: one owner goes away,
through the region's `dealiasRef` where it has one, as the value's death where the
region is `Move`, and as nothing otherwise; a tuple's owning elements one by
one. A hollowed variable's owner goes away the same way, through a
`HollowNode` instead, and its death is hollow.

## 5. What it injects

Flow is not a read-only analysis. These mutations, all of which generation
depends on:

| Injection | Where | Generation uses it for |
| --- | --- | --- |
| `BlockRetTag` | `blockFlow`, for any block not already ending in one | a loop block, **and** a regular block ending in an expression, both get theirs here — it is where the dealias list hangs |
| `RefCountTag` | `flowInjectRefCountAmt` | `genlRegionAlias(val, amt)`: the region's `aliasRef`, once per owner added |
| `dealias` lists | `flowScopeDealias`, onto every `BreakRetNode`; rebuilt by the drop-flag client (`dropApplyExit`) for each exit of a function it walked | `genlDealiasNodes` replays them |
| `FlagFirstAssign` | `assignlvalrtype`, when the variable is uninitialized, moved out or hollowed, or is a match's binding by reference; set or cleared by the drop-flag client from each path's state | `genlStore` skips releasing a previous value the variable does not hold whole |
| `FlagPartNoPrior` | `assignlvalrtype`, on a field or element of a local's own value when the local is hollowed (or is a match's binding by reference); the drop-flag client likewise | `genlStore` skips releasing the part's previous value |
| `FlagDropTest` | the drop-flag client, on a store's target where whether its variable holds its value differs by path | `genlStore` releases the previous value only when the variable's drop flag says it is there |
| `FlagMoveOut`, `FlagHollowOut` | `flowMoveSource`, on the name use a value moves out of, or out through | the path walk follows the move along each path; `genlDropFlagUse` clears, or sets hollow, the variable's drop flag there |
| `HollowTag` | `flowScopeDealias`, in a `dealias` list, for a hollowed variable or one whose part the scope hands back; `assignSingleFlow`, wrapped round the value stored into a hollowed variable (and the drop-flag client, where a later pass of a loop reaches the store hollow) | `genlHollowRelease`: the owner goes, and a death frees without what moved — after the new value is evaluated, for the wrapper, as `genlStore` orders a whole release; with `test` set, only when the drop flag says hollow |
| `DropFlagTag` | the drop-flag client, in a `dealias` list, round the release of a variable whose state differs by path there | the release runs only when the variable's drop flag holds the state it names |
| `VarDropFlag` | the drop-flag client, on a variable given a flag | `genlDropFlagBegin` makes the flag where the variable begins; each store over it, and each marked move, updates it |
| `TempTag` | `flowTempRead`, round a temporary where it is read or thrown away; `moved` by `flowTempHollow`, `kept` by a move out of it by value or an extending borrow ("Temporaries", below); `walkvar` by the loan walk (§6) | `genlTempKeep` keeps its value in a slot; the end of its statement, condition or operand finalizes it (`genlTempsEnd`), hollow where `moved` says; a `kept` one is never finalized |

**A reference-count node is built only for a counted reference, or a value
holding one.** `flowInjectRefCountAmt` returns early unless the type is a
`RefTag` or `VirtRefTag` into a region with `aliasRef` (`flowIsRcRef`,
`regionIsCounted` — a virtual reference is counted exactly as a single
reference is), or a struct, enum, tuple or array whose death releases one
(`flowHeldCounted`); for a tuple it fills the node's `counts` array with `amt`
per element that is or holds a counted reference and `0` per other element,
`amt` then holding the element count, and generation's tuple arm adds the
owners to each such element after an `extractvalue`. The struct, enum and array
arm (`genlAliasHeld`) mirrors the death: through each field of a struct, the
variant an enum's tag picks, and each element of an array. A reference into a
`Move` region (`Uni`) and a `uni`-permissioned reference into one with `aliasRef`
are both move types and take the move path instead, as does a tuple carrying
one. A reference into a region with neither is copied with no node at all.

**Scope dealiasing.** `flowScopeDealias` walks the variable stack downward from
the top to a start position, so release order is the reverse of declaration
order. Per variable: one that was never initialized or was moved out on the
path being walked is skipped, whatever its type, because it owns nothing to
release or finalize — in a function whose drops the path walk decides, its
lists replace these, each variable released as every path to that exit
says ("Drop flags"); so
is a match's binding, which owns nothing (`flowMatchBound`); so
is one the scope hands back, which is the caller's to release or finalize, and
`flowIsScopeResult` matches it against the result expression, walking a
`VTupleTag` element by element, a recast to its operand, and a match's binding
to the matched value. A move-typed
array element handed back matches the variable it is taken from
(`flowIsScopeResultOwner`, the walk through elements and owning dereferences
that `flowMoveSource` takes), because moving an element out gives up the whole
variable; releasing it would finalize the element again in the caller, and what
else it held is not released. The whole value, `*b`, taken out
through the variable's own owning reference does not exempt it: the variable
still owns the allocation, and its entry is a `HollowNode` naming what moved,
so the memory goes back without it. A copied part matches nothing, and a field
handed back was refused. A block or an `if` used as a move value matches what
it hands back — its final expression, each `break` that leaves it, each branch.
A local it hands back on only some branches was moved there, and marked
(`blockResultMove`), so the path walk releases it by its drop flag on the
others, and does not exempt it. The exemption is the result's own and is not
deactivation, because each `return` builds its own list: `if c {return a;}`
exempts `a` on that way out only, and `a` is still usable and finalized on the
path that goes on. The match is on the
declaration the result's name resolves to, not on the name: a `return` asks over the whole function's
stack, where an inner block's `a` and an outer `a` both sit, and only the one
handed back is exempt. What survives both is released as its type dies: a
struct or an enum has a drop (`itypeGetDropFnDcl`), and the list gets a call
to it on a `&uni` borrow, positioned on the result expression, or on the jump
that ends the scope where there is no result expression — a `continue` hands
back no value; anything else with anything to do as it dies
(`itypeNeedsFinal`) — an owning reference, single (`RefTag`) or virtual
(`VirtRefTag`), into a region whose release does something (`dealiasRef`, or
`Move`: `regionReleaseActs`), or a tuple or an array of values that finalize or
own such a reference —
is added to the list itself, and generation finalizes it in place
(`genlFinalizeAt`), a tuple element by element, an array in element order. A
tuple carrying a `Uni` reference is a move type, so destructuring or copying it
deactivates the variable and the scope releases nothing of it.

**The result expression is walked before the list is built.** `blockFlow` calls
`flowLoadValue` over a block's result — a `return`'s, a `break`'s or an injected
`blockret`'s — and only then `flowScopeDealias`, because the walk is what marks
a variable moved. A local handed to a call in final position, `hold(a)` as the
last expression, has left the scope by the time the list that would release it
is built. The list is built against the result node as it stood before the
walk, which is the node whose name the exemption above is about.

**Where a jump's start position comes from.** `BlockNode.flowmark` is the flow
stack position `blockFlow` recorded on entering that block. A `break` or
`continue` passes its *target* block's mark, through `blockJumpMark`, so it
releases from where it stands down to the block it names rather than its own
scope alone; `return` passes 0, the whole function. The mark is transient — set
by `blockFlow` and valid only while flow is inside that block — and
`blockJumpMark` falls back to the current position for a jump whose target
failed to resolve.

### Temporaries

A temporary is a value an expression makes that nothing takes — not bound,
stored, passed by value, handed back or moved — whose death does something
(`itypeNeedsFinal`), or which a borrow points at, whatever its type; it dies at
the end of the statement that made it, newest first
(`doc/manual/rec-methods.html#initfinal`). Flow finds each where it is read or
thrown away and wraps it in a `TempNode` (`flowTempRead`); generation keeps it
in a slot and finalizes it at the end of its part ([Generation](generation.md),
"Temporaries"). A temporary is never a variable here, so it has no flags and
no drop flag; the loan walk gives one a stand-in variable where a borrow of it
is made (§6, "Temporaries"). What Rust's rule extends past its statement — what
a variable's initializer borrows, or the owner it lends — is no temporary by
flow's time: type check made it a hidden local of the block
([VarDcl](../nodes/vardcl.md), "Temporaries an initializer extends").

**An operator's rewrite is one statement.** An operator changing its operand
in place is rewritten to a block, `{let tmp = &mut x; *tmp = *tmp + 1}`
(`fnCallOpAssgn`; `contentsLower` for `<-`), flagged `FlagKeepTemps`: a
temporary its first statement makes (`mk().n += 1`, or the guard of
`(&mut *p).n += 1`, which holds a lock) dies at the block's end, after the
store, in generation and in the loan walk alike, not after the declaration
that borrowed it. That temporary holds nothing past its statement (it is no
holder), which suits an operator and not a loop that appends across its passes
while it reads: the receiver of a `<-` list holding an `each` is a variable of
an ordinary name, a holder, so the loop's reads and its appends are checked
against each other (`xs <- each xs` is refused).

**A lock's guard** (`FlagLockAcquire`, [references](../nodes/references.md),
"Lock permissions") is a conversion that is a temporary itself and takes its
operand: `flowLoadValue` moves or copies the operand into it
(`flowHandleMoveOrCopy`, counting a copied owner) rather than wrapping the
operand as a temporary of its own.

**A lock's guard gives its lock back at the last use of its borrow.** A guard a
local's initializer extended is a hidden local (`tempLocalName`) that dies with
its block, but the lock it holds goes back earlier: the borrow is the only way
to the value the lock guards, so once nothing holding the borrow is used again
the lock protects nothing. The last use is found forward, as a frozen borrow's
is (§6): at each point a guard might give its lock back -- after each statement
of a block, and at the start of an `if`'s arm (`pwLockPoint`, from `pwStmts` and
`pwBlock`) -- every variable holding a loan rooted at the guard
(`loanSetRootedAt`) is given a live mark for that point
(`loanLockLive`, kind `PendingLockLive`), which its next use fires
(`loanUse`) and reports nothing. A point is no candidate where an operand still
in flight (`loanFlightRootedAt`), or the stand-in of a statement's temporary,
carries a loan of the guard: those are used after it with no name to fire a
mark. A mark is fired for good by a use on any path, so a point whose mark is
never fired has no use after it on any path: the walk's end
(`pwLockApply`) makes each such point a statement of its block, a
`DropFlagNode` flagged `FlagLockGive` (`flowLockGive`) with no release of its
own, and flags the guard `VarSeamHeld` so generation gives it a flag. Of one
guard's points in one block only the first is made, every path reaching the
others passing through it. The marks are facts of the holders, so they join with
the paths, go round a loop until it settles and are dropped by a holder's death
or reassignment, as pending conflicts are. Nothing is given back inside a
`parallel each`'s body (the statements are an outlined function's), or an
operator's rewrite (`FlagKeepTemps`). A guard in scope at a generator's `yield`
is still refused (`ErrorGenFrame`) though its borrow is dead and its lock gone.
Generation ([Generation](generation.md), "The allocation header") releases the
guard if its flag says it holds its value, and says it no longer does; the
scope's end, and every exit, find it gone.

**Where a value is a temporary.** `flowIsTemp` is the test: an expression that
does not read a place that keeps its value (`flowIsLvalRead`), and is not an
assignment (its value is what its target keeps), a literal, a call that never
returns, or one of flow's own wrappers. `flowTempRead` is called where a value
is consumed without being taken:

| Site | What |
| --- | --- |
| `blockFlow`, an expression statement | a value thrown away: `mk();` |
| `blockFlow`, the final expression of a block that throws its value away (`blockDiscards`: a loop's, or one with no value, as a statement's and a statement `if`'s branches are; a function's own block only when it returns nothing) | the same; and the block hands nothing back, so a local its final expression names is not exempted from the release (`flowresult` is NULL) |
| `flowLoadThroughRef` | the value a dereference, a field access or an index reads: `mk().n`, `*mkso()`, `mkarr()[1]` |
| `flowLoadValue`, `CastTag` and `IsTag` | the operand of an `is`, and of a cast that does not hand its operand on (`flowCastHandsOn`): an owner lent as a borrowed reference (`g(mkso())`, `mkso().get()`), a conversion |
| `borrowFlowPlace` | the root of a borrowed place: `&*mkso()`, as a method borrowing its receiver builds; and, through `flowTempBorrowed`, a value borrowed itself or a part of one, `&mk()`, `&mk().n`, `&(a + 1)`, `mk().get()`, whatever its type: the borrow needs it in a slot, and the loan walk a root that ends with the statement. One whose death does nothing is `kept`, so generation pushes no finalization for it |

A value taken — a variable's initializer, an assignment's value, an argument,
a field of a literal, a returned or handed-back value — reaches
`flowHandleMoveOrCopy` or a block's result instead, and is never wrapped.

**A temporary takes its value** (`flowTempTake`, from both functions above). A
branch's or a block's value has no mark of its own: `blockFlow` and `ifFlow`
walk each arm, and the arm's source is moved only by whoever takes the whole
value (`flowHandleMove`, whose `flowMoveSource` walks the arms and breaks). A
temporary that dies finalizes the value, so it takes it too: where the value
moves (`flowValueMoves`: a `uni` owner an `if`, `match`, loop or block hands
on) its source is moved, so `(if c {a} else {b}).n` leaves `a` and `b` unusable,
with a drop flag releasing whichever arm did not run; and a tuple literal's
elements are each moved or copied into it, a counted one gaining its holder.
`TempNode.takes` says so, and the loan walk then walks the value as a move, so
a borrow of a source still live is refused (`ErrorFrozen`). Three rules (row 982):

1. A branch, block, loop or tuple value that moves is moved into its temporary
   whether or not anything is finalized: whether a program compiles must not
   change when a type gains a `final`. With nothing to finalize
   (`flowTempHold`) the temporary is `kept`, so the loan walk sees the move,
   generation allocates a slot and finalizes nothing. A non-owning reference
   an arm hands on, and a compound assignment's block value, move nothing.
2. A value written to where it stands, `(if c {a} else {b}).n = 5`, is that
   temporary too (`flowTempTarget`, from `assignFlowLvalReads`): the arm's
   source moves into it and dies with the statement, a fresh arm included.
   Only an `if` or block base is covered; a call-result target is untouched.
3. A loop's value handed back (`blockResultMove`) moves its owners like an
   `if`'s: each owner is finalized once.

**A value moved out of a temporary.** `flowMoveSource` reaching a `TempNode`
through a dereference is a move out
through a temporary sole owner: the move is noted in the node's `moved`
(`flowTempHollow`), and the owner is released hollow, as a hollowed variable
is. Reaching one by value marks it `kept`, as a local array an element moved
out of is left unreleased.

**A borrow of a temporary does not keep it.** A borrow of a temporary that
outlives its statement — `let r = id(mkso())`, `let r = mkso().me()`, a
`return` or a store of one — is the loan walk's to refuse where it is used
after the temporary dies (§6, "Temporaries"), so the temporary is finalized at
its statement's end all the same. So is a temporary a raw pointer was made
from: nothing follows a pointer, and `let p = id(mkso()) as *R` leaves `p`
dangling once the statement ends, as a pointer to a local does after its
block. Keeping it valid is the programmer's job. No walk keeps a temporary;
only a move out of it by value or an extending borrow (`varDclExtend`) sets
`kept`.

## 6. The loan walk

A second walk, the path walk, over a function a gate marked, once `blockFlow`
has found no error in it (`fnDclTypeCheck` calls `flowPathWalk`,
`ir/flowpath.c`). It has two clients, each with its own gate, and a function
either marks is walked once for both. The loan gate's client enforces
**freezing**: a borrow held in a local freezes its source until the borrow's
last use (`ir/flowloan.c`); and **escapes**: what is returned, or stored where
it may outlive the function, holds no loan of the function's own storage.
Walked for drop flags alone, it makes no loans. The
drop gate's is **drop flags** (`ir/flowdrop.c`, "Drop flags", below). On a GPU
target the loans have a third client, which refuses a reference chosen at run
time ("GPU targets", below), and every function is walked for it.

**It is read-only while it walks.** It injects nothing and changes no node, so it may walk a
loop body more than once; that is its difference from the main walk, which
mutates and visits each node once. What the drop-flag client decides it applies
once the walk is done. It walks the tree as `blockFlow` left it,
through the `RefCountTag` and `HollowTag` wrappers, every block ending in a
jump or a `BlockRetTag`, and fails with `errorUnreachable` on a value tag it has
no case for, as `flowLoadValue` does.

**The words.** A *place* is a root and a path (`Place`). The root is a variable
— local, parameter or global — or what a borrowed-reference variable points at:
`*r`, `r.x` through the injected dereference, `s[i]` on a slice. The path is
steps: a field, an element (any index — `a[0]` and `a[1]` overlap), a
dereference of an owning reference. Two places overlap when they share a root
and one path is a prefix of the other, step by step; only two different fields
are disjoint. Nothing is tracked through a raw pointer.

**`*&x` is `x`.** A borrow written where it is dereferenced makes no root of its own:
the place is the one borrowed (`pwDeref`, which still drop-checks and accesses that
place as the borrow would). A read-only one (`&`, `&imm`) makes no loan. One that may
write (`&uni`, `&mut`) keeps its loan (`Place.kept`), which every view of what is
dereferenced holds beside its own, so `let v = &*&uni x` leaves `x` borrowed as
`let v = &uni x` does. So `&(**&o)[0usize]` borrows what
`&(*o)[0usize]` does, and a store or a narrowing through one is judged by the place's
own name. The checks that read a place expression without walking it strip the pair
too (`reshapeUnborrow`: `pwStoreTarget`, `pwReceiverFieldOwner`, `pwStoreOverField`,
`reshapeLocalRoot`). The borrow an index with `FlagBorrow` is made on is not such a
dereference: its result is that borrow's.

**A borrow any other value yields, then dereferenced.** So too for a borrowed reference
that is no place: the value of a block, an `if`, a `match` or a slice borrow (`*{&o}`,
`*(if c {&a} else {&b})`, `(&[]o)[0usize]`), of an assignment (`*(r = &o)`), of a call
(`*pass(&o)`, a method's, a function reference's or a closure's), of an element or a field
of a value made here (`*(&o, 1).0`, `*H(&o).r`, `*[&o][0usize]`), or of an owner's
referent (`**Uni[&T](&o)`). `pwThrough` finds no place in the value, and which place it
points at the walk does not say, so it holds what the value carries in a stand-in
(`pwYieldStandIn`) and reads the dereference through it, as through a name given the value
(`let r = pick(&a, &b); *r`). The place stands for every place the value's loans name, a
call's result carrying those its signature gives it ("What holds what"): a view made
through it holds the loans of each, and is marked for the shape check as one through a name
is, and a store through it lands in each. A borrow written there is not such a value (above),
and the one an index with `FlagBorrow` is made on is left as it is. A value made of several parts is read whole, so
an element of a tuple carries its neighbours' loans too. The loans of borrows that may write
are kept on the place too (`pwWritingLoans`, `Place.kept`), as `*&uni x` keeps its own,
but a borrow copied out through a call's result drops the ones the call made of its receiver
and lent arguments (`pwSlotRead`). The stand-in is a temporary and dies with its
statement: a view made through it keeps what the reference borrowed in its own `Loan.way`, not in the
stand-in (row 969 removed `PathVar.yielded`, which kept the holds past the statement). A reference that is no borrow and no place (an owner)
is not followed this way. `collection_flow_yielded_value_deref` pins the refusals and
`collection_yielded_value_deref_success` what stays accepted.

**Cone's `mut` is not Rust's `&mut`.** `uni` is Rust's `&mut` (one active
reference); `mut` is shared mutable within a thread, `ro` a view others may
change (`mem-permissions.html`). So how a place is reached decides what a borrow of it
may freeze. A place is reached **as `uni`** when no reference on the way to it
may alias: a local (its only owner is the stack, whatever its declaration says),
a field of one, or what a `uni` reference points at. It is reached through a
**shared path** (`Place.shared`) when a reference on the way — the borrowed
reference its root is read through, or an owning reference a step dereferences
— has `MayAlias` (`mut`, `ro`, `imm`, `opaq`, `mut1`); `Place.sharedlen` is how
many steps lead to that reference (0 when it is the root's). A dereference cut
off by the step limit is not marked shared, so the place is held to the
stricter rule.

`Place.shared` is set by the borrowed reference the root is read through, so a
`uni` one read from where others reach it (`**o`, `o` an `Rc[mut, &uni T]`;
`**m`, `m: &mut &uni T`) leaves it clear. **`Place.uniway`** records that: the
last reference does not say others may write, but the way to it does
(`pwWayWritten`: some reference before it writes by a shared path), or the
variable it is read from holds a borrow of such a place (`pwHoldsUniway`:
`let x = &**o`, `&imm **o`, `&uni **o`). It is asked only by the shape check,
which then treats the place as one others write by: a borrow into it is marked
(`pwShapeLent`, `pwOwnerLent`), whatever the freezing
did; a store through it reaches what the root variable holds (`pwShapeStore`);
a method called on it has no receiver that is the only name (`pwShapeCall`); the
loan's roots include what the root variable borrows (`loanRootsNote`); and a
loan of it excludes no writer (`pwHeldExcluding`). It changes no loan's kind and
no freezing. A loan read through such a place that a view holds is one whose roots reach
past the locals (`loanShapeRoots`: `rootsext`, as for an owned, far or global place), so a store
through any other holder of the `Rc` asks it (`let r = &**o; let v = &(*r)[0]; **o2 = ..`).
An `Rc[mut, ..]` handed *by value* to a call is walked for the borrows it holds, as shared
(`pwReachByValue`, `shared`): the callee sees no other holder, so only the caller's loan of
what the result or another argument now views can say so (`put(o, &mut out)`, `get(o)`, for
`Rc[mut, &uni List]` and `Rc[mut, &mut List]`). A plain `Rc[mut, List]` by value holds no
borrow and is not walked. A borrow made through a lock (`g`, `&mut *shared`) is not such a way: no
other holder reaches the value while the lock is held. A view through `&mut *shared`'s guard is
one read through a `mut` borrow of the reference, but not through one that is a lock's guard's:
`loanShapeRefView` leaves the borrow of a guard out of what makes a view `refway`
(`loanHoldsUniqMutOffLock`), so it is the shared-path view the `&*shared` borrow gives, and a
call handed some other writable `List` is asked nothing under it.

A *loan* is one borrow (`BorrowTag`, `ArrayBorrowTag`) of a place, the same
loan each time a loop walks it again. Its kind comes from the borrow's
permission and the place (`loanKindOf`):

| Kind | Borrow | Of a place reached |
| --- | --- | --- |
| *exclusive* | `&uni` | either way |
| *shared* | `&ro` (the default `&`), `&imm` / `&imm` | as `uni` / through a shared path |
| *alias* | `&mut`, `&mut1` / `&ro` | either way / through a shared path |
| *pin* | `&opaq` | either way |

A *holder* is a local or a parameter whose type carries a borrow
(`itypeCarriesBorrow`): a borrowed reference, or a struct, enum, `Option`,
tuple, array, list or owner holding one. It may hold loans, and holds them as
a whole variable: a struct holding two borrows keeps both sources frozen for
as long as either field is used -- but for a struct declaring lifetimes,
whose loans are kept by lifetime (below, "Slots"). A key, a reference of an
invariant lifetime (`&'=a T`), is no borrow: it ends with no scope, so it
holds no loan and makes nothing a holder, and the walk never sees it; its
arena and its brand are type check's ([Type Check
Reasoning](type-check-reasoning.md), "Invariant lifetimes: brands"). The
variable a `match` keeps its scrutinee in, and each binding a `case` makes,
are holders like any other. A parameter holder starts out holding its *caller loans*
(`loanCaller`, `pwCallerLoans`): stand-ins for whatever the caller lent
through it, which nothing here conflicts with (the caller froze it) and which
outlive the call; they are linked from no variable, so no access meets them.
There is one per part of what the parameter lends (`LifePart`,
`ir/types/lifetime.h`): what its own borrowed reference points at, near; and
what that holds, far -- or what a parameter passed by value holds, both near
and far, since it stands for every borrow the value holds, however deep --
whole, or, for a struct declaring lifetimes, one per lifetime. Each stands for
its part's lifetimes: a value may carry it out of the function only where the
result's type holds one they flow to, and into what a parameter points at only
where that holds one (below). The own part stands for exactly the place the
reference points at, so a value read through the reference, or a borrow of
something further on through one that may alias, does not carry it
(`pathSetThrough`). A parameter whose
own reference is written `'static` holds a global borrow, and so no caller
loan; nor does a part of a parameter a type parameter's `'static` bound makes
global (`lifePartStatic`: every lifetime the part holds ordered at least
`'static`, which only a bound's pair `'+T >= 'static` says). A parameter that
holds only `'static` borrows (a `&uni W` whose field is `&'static uni T`:
`lifeHeld` is NULL, `lifeHeldStatic` is not) is given the far (and, by value,
near) *Held* caller loan all the same, so a call handed two ways to the place
that field points at sees the loan both carry (`loanArgsTwice`, Row 1060). That
loan stands for global borrows (`loanStaticOnly`): it is global for every check
that asks (a store into a global or a `'static` field, a return, a bound),
and `lifePartFlows` lets its part flow anywhere. An *access* is
what an expression does to a place:

| Access | Conflicts with a live loan that is |
| --- | --- |
| a read, a copy out | exclusive |
| a read-only borrow (`&`, `&ro`) | exclusive |
| an `&imm` borrow | exclusive, alias |
| a write — `=`, an operator changing it in place (`+=`, `++`, a `<-` whose method takes `self: &mut`; one taking `self: &` is a read-only borrow), one side of `<->` — or a `&mut`/`&mut1` borrow | shared or exclusive |
| a `&uni` borrow | any but a pin |
| a move, a replacement of the whole (its old value finalized), the end of its scope | any, a pin too |
| an `&opaq` borrow | none |

An alias loan needs only its source alive, and a borrow of it to promise no
more than the path can: others may read and write it through the shared path
anyway, so freezing it against them would protect nothing. But the part of the
path *before* the shared reference — the field of a local holding a `Rc[mut, T]`
owner — is reached as `uni`, and the loan reads it: an access to a place with
fewer steps than the loan's `sharedlen` meets an alias loan as a shared one, so
`h.p = Rc[mut, Pt](..)` or `&mut h.p` while `&mut h.p.x` is live is refused,
since either could release what the borrow points into. A source reached
through a borrowed reference is never ended by anything done here — reassigning
`r` leaves `*r` alive — so an alias loan of `*r` conflicts with nothing a
function can do but a `&uni` or `&imm` borrow, which the type check already
refuses through a `mut` or `ro` reference (`ref_typecheck_perm`).

**A loan through a borrow field is of what the field points at** (`loanBesideFar`). A
reference read from a field of what a root points at (`self.text`) makes a place rooted
`*self` and `far`: somewhere a borrow or more past it, with no path back to the field. Such a
loan (`text.slice(..)`, `&(*self.view)[0]`) is not met by an access of a part of `*self`
(`pos`, `text` itself, a field of an inline field), whatever the access, since what `*self`
points at is not its own and nothing done to that part frees or moves it. One condition:
the loan is reached through a shared path from the first reference read (`shared`, no
`sharedlen`: `imm` or `ro`, or `mut`, whose alias loan a write passes anyway), because a
`uni` reference is the only way to its referent and handing out the field (`<->`, `&mut`)
hands that out. The part may hold an owner or a collection (`toks.push(word)`, `name =
Uni[str](..)`): a value that borrows from what it owns itself is the case that would make
storing over the owner free what the view reads, and `loanSelfLent` (row 1049) refuses to
lend such a value writably, and `loanSelfMoved` (row 1067) refuses to move one, so code in a
method cannot reach it (`var t = s; t.m()` is refused). So an access of `*self` whole and one made through another borrow field
(`self.buf.push(..)`, far too) still meet it. A part reached from a reference
that was not itself a variable (`*w.r`, its type not on the place) is not told apart, and
meets it.

**A `mut` borrow of a place reached as `uni`** is an alias loan too (`Loan.uniq`): the
source is one more `mut` alias while the borrow is held, so a local, a field of one,
what a `uni` reference points at, an owner's contents or a `uni` slice's element may
be lent `&mut` any number of times (in one call, held in locals, held in structs), and
read, written and borrowed beside them; only what needs the source unique conflicts
(a move, a replacement, its end, an `&uni` or `&imm` borrow, as the table says).
`&mut1` is lent as `&mut` is: its reference may be copied and a copy writes, so every question
"may another name write?" is answered for `mut1` as for `mut` (`permWriterFlags`). The
rest is the shape rule, which a source another name reaches is asked of, and which the
source of an alias loan has other names for. So long as a loan is the only `mut`
borrow of its source, nothing differs from the exclusive loan it replaced: the loans a
returned borrow carries into a shape-changing value, and a narrowed enum reference,
are *lazy* (`loanShapeLazy`) and unmarked. Another name for the source met while
the loan is held -- an access that an exclusive loan would have conflicted with and the
alias loan lets through (`loanAliasLets`: a read, a read-only borrow, a `mut` borrow, a
write), by the local's name or by another borrow, in a holder or in flight -- is an
*event* (`loanAliasMet`): the loan is `aliased`, every lazy loan still held is marked
(`loanShapePromote`), a read-only loan of the source then excludes no writer
(`loanExcludesWriters`), and the shape check follows from there as it does through a
shared path (below: parts (a) and (b), the stores, the enum rule). A loan that points
only into function-local storage (`Loan.roots`) is reached only by a call or a store
that reaches one of those locals (`LoanReach`, `loanShapeReaches`: the loans its
operands carry), so a call handed only other storage is not asked, and the excuse a
local lent whole has -- it can reach a collection only through a reference it holds --
does not apply to a local the loan points into (`reshapeCall`'s `mine`). In that
mode (`reshapeReachMode`) an owning virtual reference, which names no lifetime and so
holds no borrow of a local, is not followed. A read-only reference is followed to the
shared `mut` owners it holds and to the `&mut` borrows it holds,
both marked `ReachSharedOwner`, since each can be copied out and written through
(`let q = *x; *q = ..` on a `& &mut List`, or `let q = g.m` on a `&Guard`). Two more
cases an exclusive loan covered: an access that changes a collection *held by value*
inside the loan's container (a struct whose method lent an element: `w.entities.push(x)`)
is refused where the loan is (`loanInnerChange`), since the shape check asks about
the struct and not what it holds; and a read-only borrow written as an operand of the call
making a `mut` borrow of the same local (`step(&w, &mut w.entities[0])`, `p.m(&p)`) is
made an alias loan (`loanFlightOwnRo`), the callee taking it as a view others may change.
A borrowed argument other than a receiver that the result carries (`pwLentArg`) keeps the
exclusive freeze: a generator over a `&mut List` reshapes its own list.

**A second name for the borrow is an event of its own** (`loanCopied`, `Loan.copied`, on
the loans the value carries). One `mut` borrow held in one place is the exclusive loan of
the walk's freezing; once copied, two variables, or a variable and a callee, reach one
place, so the borrow excludes nothing through itself (`loanIsExclusive`), whether it is
an alias loan or one a call returned and froze (`loanFreezeWritable`): each view held
through a reference holding it is marked for the shape check, and so is each made later.
The borrow's source is no more aliased than it was, so an element borrowed from a local
list and handed on is still a name for the element alone, and a copy of a view marks
nothing beneath it (`loanBeneathView`: `&mut (*r)[0]` is not another `r`). A second name
is made by: a copy of a value that carries a borrow it may write through (`pwPlaceValue`:
a local, a field, an element, an argument); any borrow of a variable that holds such a
value, which reads it out (`pwLend`: `&r`, `&mut r`, a closure's capture), kept or handed
to a call; several values given from one expression (`pwAssign`: `a, b = f(&mut l)`);
and a writing reborrow of the whole or a field through the reference, which another
variable keeps (`loanHeldBy`: `let b = &mut *r`). A value read out of a variable the
compiler made, as a match binds from the one holding what it matches, copies nothing
(`loanVarIsMade`).

**A borrow through a reference keeps where it points.** A view taken through a reference
variable (`&(*r)[0]`) points where `r` pointed as the borrow was made, whatever happens to
`r` after. Its loan is of `*r`, and the mark for the shape check may come later (a lazy loan
promoted, a view marked once the reference is lent), when `r` has left scope or holds another
borrow. So the loan keeps what `r` held where the borrow was made (`Loan.way`: the union over
the paths and a loop's passes), and its roots, with whether it is in a `var` global, are taken
from that (`loanRootsNote`), not from what `r` holds at the mark. A later pass of a loop that
adds to it notes the roots of a loan already marked again, since the pass may find the loan
frozen and mark it no more.

A holder reaching its loan's source through the loan — `*b = 9`, `r.x` — uses
the holder; it does not access the source.

**A change through a borrow of a reference variable is a change to what the reference
points at** (`pwAccessBeyond`). The loans of a borrow of `*r` -- `&imm *r`, and a view
taken through it -- are rooted at `r` as what it points at, which an access rooted at a
second variable would not meet: `let m = &mut r; **m = v` writes `*r` as `*r = v` does.
So a change (a write, a `mut` or `uni` borrow, a move, a replacement) made through a
reference read through another (`**m`, `**b.m`) is also asked of `*r` for each borrow of
`r`'s own storage that writes, among those the root variable holds; and a call handed an
argument that may write through it (`drop1(&mut r)`, a struct or closure holding it; the
function value called) is asked the same, as a write by the callee. Repointing `r`
through such a borrow (`*m = &uni other`) writes `r`, not `*r`, and a read is no change.
A view of `*r` that the shape check follows is left to it, which asks of the same store
and call ("A reference variable lent writably", below), so that one fault is reported
once.

**What holds what.** Each expression walked yields the loans its value may
carry (a `PathSet`): a borrow, its new loan and whatever the holder at the root
of the borrowed place holds (a reborrow `&mut *r`, or `&r`, keeps what `r`
holds; so does the borrow type check builds from a `&uni` variable or slice
passed where a borrowed reference is wanted, `&`, `&mut` or `&uni`, which is
why `g(p); g(p)` is no move: `iexpCoerce` rewrites `p` to `&perm *p`
(`borrowUniReborrows`, `borrowDerefOf`; an `ArrayBorrowTag` of the slice's
dereference for a slice), as does `varDclTypeCheck` for a local declared with
that type or inferred from the initializer); a holder named, or a place read through it, what it holds, if
the value read can hold a borrow; a cast whose type can hold one, what its
operand carries — a recast, a borrow coerced to a virtual reference, and the
conversion a `case` binding makes of the matched value alike; an `if`, a
block, and a tuple, struct or array literal, the union of theirs; a call,
below. An owning reference coerced to a borrowed one (`let b: &Pt = u`,
`u` a `Uni[Pt]`: a recast from an owning to a borrowed reference; or `let b
&<App = v`, `v` a `Uni[App]`, between virtual references) is a borrow of
what it owns, `*u`, so `u` may not be moved while `b` is used
(`pwOwnedLent`). One coerced to a `&uni` or `&mut1` arrives already rewritten
by type check to the borrow `&uni *u`, since a recast to a move type would be a
move of `u`. A holder's declaration, or an assignment to the whole of it,
*replaces* what it holds with what the value carries, but for the loans of a
place reached through the holder itself (`pathSetWithoutThrough`,
`loanNamesThrough`): storing over `cur` makes the name `*cur` say another
place, so in `cur = next(cur)` the borrow of the old `*cur` is not held by the
new `cur` (a caller loan, which stands for what the caller lent, stays; so do
the loans the old `cur` held, which the borrow carried along, and any loan held
through another variable); moving it away whole leaves it holding nothing.

**Near and far.** A value's loans are of two kinds, kept apart in its one set
(`LoanFar`, a bit on the loan's id there): a *near* loan is of a place the
value's own borrows point at — what a reference points at, what a struct's
borrow fields do — and a *far* loan is one those places hold in turn, a borrow
or more further on. `var q = r; var p = &mut q` for a parameter `r`: `p`'s
loan of `q` is near, and the caller loan `q` holds is far, since `p` points at
`q`, the function's own, and reaches the caller's place only through it. Where
the walk cannot tell which a loan is -- a call's result, what a call may store
-- it is both, an entry of each kind (`pathSetUnsure`). So a loan *only* near
is exactly where the value points, and held by it nowhere further on: each
reference layer's loans are its own. A borrow's new loan is near; a borrow of a
holder's own storage (`&mut q`, `&mut h.f`) makes what the holder holds far,
while a reborrow through it (`&mut *r`, `&mut r.f`) points where it does and
keeps each loan as it was. A value read from a holder's own storage carries
its loans as they are; one read through a reference (`*p`) carries none only
near, which is of the place it is read from, and each far one as both, since
which of them the value's borrows point at is not known (`pathSetThrough`):
`*z` for `z = &mut pp` carries what `pp` holds, not `pp`. A parameter's own
caller loan is near, what its reference points at holds far. A place reached
through a reference read through another (`**pp`, `*r.g`) is `Place.far`: it
stands for anything a borrow or more past where its variable points. A borrow
of one (`&**pp`) carries what `pathSetThrough` gives where the inner reference
may alias, since a copy of it points there as well; where it is `uni`, the
borrow is a reborrow of it, which lasts no longer than the outer borrow (Rust's
reborrow through `&'a mut &'b mut`, `'a`), and keeps every loan, both near and
far.

A borrow copied out of what a call lent (`*(&mut b.kids[i])`, `*l.at(i)`, a
deref of the call's result or of a reborrow of it, the value read being a
borrow itself) carries what the call's receiver holds, not the loans the call
made of the receiver or of the references it was lent (`pwSlotRead`, with
`pwOwnCall` and `pwOwnLoans` recording them as `pwCall` ends). The copy points
at what the slot holds, not into the list's block, so a later push does not
move it. A call's result is unsure (near and far), so `pathSetThrough` could not
tell this loan from the receiver's. Only a deref of the call's own result is
read so; the reference to the slot and a name holding it keep the loan.

**Blind.** A closure's hidden struct holds a loan for each variable it captures,
and its `()` signature says which of them a result, or a store through a parameter,
can come from ([closure](../nodes/closure.md), "Lifetimes"). The loans of a
capture it gives out to nothing are marked `LoanBlind` where the literal
constructs the struct (`FieldDclNode.capblind`, set by `closureCapsBlind`; a near
loan and a far one separately). The closure keeps them, so what they borrow stays
frozen while it can be called; `pwArgCarries` drops them from what a call hands to
a result or a place whose type cannot hold a closure (`pwHoldsClosure`: no closure
reachable through references, arrays, tuples, fields, variants or type arguments,
and nothing it cannot see into, such as a trait object). Nothing else could give
the borrow back: capture fields are private, and calling the closure returns only
what the signature says. This is how `map` of a closure that only reads a captured
`k` leaves `k` free while the results live.

**Past a reference field.** A borrow taken through a reference read from a field of
a struct declaring lifetimes (`&s.big.n`, `&*s.big`, `&self.list[0]`) keeps that
reference's own lifetime as well as what its pointee holds (`Place.ownslots`,
`pwLentSlots`), so a signature cannot return it under a lifetime it does not last.

**Slots.** A struct declaring lifetimes keeps its loans by lifetime, each
lifetime a *slot*: an entry of a loan set may carry a slot's tag (bits beside
`LoanFar`, `flowloan.h`), relative to the struct the holder's own type is, or,
for a borrowed reference, the one it points at. A tag is set only where it is
known exactly: a struct literal's value for a field holding one slot
(`pwValue`), a store into such a field (`pwStoreTagged`), and a parameter's
caller loan for each slot. A read of a field, or a borrow of it or of
something reached through it, carries only the loans of the field's slots and
those its struct's `where` clause lets into them (`lifeSlotsReach`), and those
with no tag, which may be anywhere (`pwSlotStep`, `pwPlaceSlots`); it drops
every tag once the value is no longer of the struct, as does a call's result,
a cast and any value built of others but a struct literal of a struct
declaring lifetimes. So `p.word()` for `word(self: &mut) &'src Array[u8]` on a
`Parser['src, 'ar]` carries what `p` holds in `'src`, not what it holds in
`'ar`. A value read through a reference field (`st: &'a mut Store[V]`) carries
only the field's slots that its pointee holds (`lifeTargetSlots`): a `V` read out
of the store holds what a `V` holds, not the reference's own `'a`, unless the
pointee writes an unnamed borrow itself. A callee may move a borrow from one slot to another where its signature
names them as one, or orders them beyond the struct's own order
(`lifeSlotsApart`); after such a call what the struct holds is no longer known
by slot, and its holder's tags are dropped (`pwCallMoves`).

A generic struct or enum that declares no lifetimes has its *type parameters* as
implicit slots (row 1410, `lifeTpSlotted`): the parameters, numbered by their place
in the generic's list, are the slots, and a field the generic writes as exactly one
of them (`Ok(T)`, `a: A`) is held in that slot (`lifeTpFieldSlots`, read from the
generic's own field, not the instance's). A literal of the instance, or of one of
an enum's variants, tags each such field's loans with its slot; a read of that
field, or `case let Err(e)` of the enum, carries only that slot's loans and the
untagged. A field the generic writes as a borrow of its own, or as something it
cannot tell, holds every slot. A conversion between an enum and its own variants
keeps the tags; every other conversion and a value built of others drop them.
A call's result of such a type (row 1411, `pwArgCarriesResult`) is tagged by slot
through the signature: each slot takes the loans of the arguments whose lifetimes
flow to the lifetimes the signature writes in that slot's type argument
(`lifeCarrySlots`, asked once per slot where `lifeCarry` asks for the whole result),
and an argument that flows to every slot, or to none the signature names, is carried
untagged. A call handed the value as `&mut` drops its tags unless the signature
names the slots apart (`lifeTpSlotsApart`, as `lifeSlotsApart` for declared
slots; `pwCallMoves`). The callee needs nothing new: its body is checked against
the names its result type writes. The lifetimes stay in signatures and loan tags and not in the instance's key;
a type parameter that also carries a declared lifetime (`Cursor['a, T]`) is not
slotted this way.

**Stores through a reference** (`pwStoreInto`). A value stored into part of a
holder (`h.r = &x`) adds its loans to what the holder holds. Stored through a
borrowed reference (`*r = v`, `r.f = v`), its loans go where the reference
points: into what `r` holds, as far loans, since what is read back through `r`
carries them, and into each holder a near loan of `r` borrows from — every
loan, for a far place — so that after `let r = &mut o; *r = Some[&R](&x)` a use
of `o` uses `x`'s loan (`pwStoreLands`). A call handed a
writable borrow of a place that can hold a borrow (`l.push(&x)`, `stash(&mut
o, &x)`, `fill(r, v)` for `r &mut Option[&T]`) may store there anything its
other arguments carry, under the same one-lifetime rule as its result below;
so that place takes them, as a store through the reference would
(`pwCallStores`, the target found from the argument by `pwStoreTarget`), each
loan both near and far and with no slot's tag, since
the callee may store what it reads through an argument, into any field. And it may store through every writable
borrow it reaches from there (`itypeWritableBorrowDepth`): through the `&mut
&R` that `&mut p` points at (`put(&mut p, &x)` for `x &mut &mut &R` doing
`**x = v`), through a struct's `&mut` field (`st(&mut h, &x)` doing `*h.r =
v`), or through one a struct handed by value holds (`st(w, &x)`, `w` holding a
`&mut &R`). So the store may land anywhere from the target to that many
borrows past it, and each place in that range is checked and takes the loans
as a store through a reference there would: a borrow past the target is where
its near loans point, two or more, anywhere its loans reach. An argument the
walk cannot key (`st(W(&mut q), &x)`) is gone by through its own loans.

The same question is asked wherever borrows are made one value, since the
borrows of a struct without lifetimes named, a tuple, an array and a closure
(whose captures are the fields of its hidden struct) share one lifetime, and a
later store through the value, or the holder's `final`, has no call to check
(`pwJoinStores`, which asks `pwPartsStore`, the body of `pwCallStores`, of the
parts). It is asked at a struct, tuple or array literal (`pwValue`; a closure
literal is the struct literal of its captures), and at a value stored in a
field or element of a local aggregate, or swapped into one, where the parts
are that value and the aggregate with what it holds (`pwJoinField`, from
`pwStore` and `pwSwap`), in both directions. A literal of a struct declaring
lifetimes is not asked: its slots say which field holds which. A part
carrying no loan reaches nothing and is not asked. A literal that is the
value an arena's method is handed, or a part of it, whose death reads no
borrow (`itypeDropReadsBorrow`, the test `pwPartsStore` applies to an arena's
values) is not asked: the arena takes it as no store (`pwArenaValue`, set by
`pwCall`). A closure's capture of a
variable is read-only when the body only reads it, yet the body writes through
a `&mut` the variable holds, so a capture counts as a way to store where the
variable's type reaches a writable borrow (`RefNode.capture` in
`itypeWritableBorrowDepth`; a plain `&ro &mut H` field does not). The report
is `ErrorCallEscape` worded for the value (`LoanEscapeJoin`). A struct or
closure that only reads the younger borrow is refused as well: the rule asks
whether it could store it. A value holding both whose store is in a callee
that is handed only the holder is caught here, where the value is made. What is
not caught: a closure whose body gives a captured `var` an arena node and stores
another parameter's borrow in it (both read through the closure's `self`, Bug
48's exception admits it).

**A closure's call stores between its captures** (`pwClosureStores`, row 1031).
A closure `[c = &l, o = &mut out]` whose body does `*o = Some(&(*c)[0])` is made
where the literal is asked (above) only when a capture is already a way to store
by its own type, and its call has no argument but the closure itself, so
`pwPartsStore` finds no other argument to ask. `pwCallStores` therefore also
asks the captures, which the receiver carries as its far loans
(`pwReachCaptured` reads them the same way): each capture that is a writable
borrow (`itypeWritableBorrowDepth`) of something that can hold a borrow, or
leads to one, is a place the other captures' loans may be stored in, with the
tail of `pwPartsStore`'s unplaced store: `pwStoreLands`, which makes the borrowed
variable, `out`, hold them, so replacing `l` while `out`'s borrow is used, or `l`
ending before `out`, is refused. That a capture's loans may be stored where
another reaches past the function is not asked here (no `loanEscape` /
`pwStoreApart`): the closure literal's join (`pwJoinStores`) asks its captures as
parts, the same pairs, and reports it once, where the closure is made. The
marks `pwReachCaptured` finds (what the captures reach, as `pwPartsStore`'s
unplaced store adds them) are added too, so a store that could change the shape
of what a capture borrows is refused (`ErrorShapeStore`). A
closure that stores an owned value, or whose writable captures hold no borrow,
is not asked; one that only reads a capture is asked only if it also holds a
writable capture of a borrow-holding type and another borrow, since the body
is not read.

**A call's own argument** (`pwSelfStored`). A callee handed `&mut c` may store
that very borrow in `c`, where `c` can hold one: `fn link(c: &'a mut Cage['a])
{ c.nest.slot = Some[&mut Cage](c); }` is a legal body, since the signature says
the borrow lasts as long as what the cage holds. So the caller holds, on `c`, a
loan of `c` after the call, and a later store over what it reaches is refused
(`ErrorShapeReshape` for a box replaced under it); where the lifetime it lends
is not one `c` holds, the call itself is (`ErrorCallEscape`). One argument is
enough, a method's receiver included. It is taken only where all of these hold:

- the argument hands over a writable borrow of a type that can hold a borrow of
  *itself*, the whole of it (`itypeHandsSelfBorrow`): a slot for a borrow of
  that type, or of a trait it satisfies (`insideMayView`). A borrow of a *part* of
  it, stored in it, is refused in the callee's body (`ErrorSelfStore`), so none
  is assumed. A slot behind a raw pointer typed as an open trait, and what an
  arena holds, are not such slots;
- the callee's body may put it there: the parameter's own lifetime flows to one
  its pointee holds, or one name ties them (the question `loanStoredApart` asks
  of that body; a store into a field of a generic instance whose type arguments
  are the slots is tested against that field's slot alone, so a borrow of `'s`
  stored where the signature writes `'n` is refused). A method with `self: &mut` on a struct declaring lifetimes ties
  nothing, and leaves no loan;
- the loan is one the argument itself borrows (a near loan), and not of an arena.

The loan may stay in what it borrows for as long as that lives, so it is asked
as an escape only where it could land past there. It is not part of what the
call is said to have stored for its result (`pwCallStores`' return). The gate
walks such a call (`flowGateCallAsk`). Not covered: a borrow held one level
further (`&mut w`, `w` holding a `&mut Cage`) stored by the callee in what that
one points at.

A value may not be stored
into what a reference points at when it carries a borrow of part of what that *same* reference
points at (`held = buf.view()` in a method, `h.held = h.buf.view()` for `h: &mut H`, or
`words.push(text.view())` into a list field): the caller lent the whole value, can change or move
the part the borrow points into after the call, and is told of no store by a call that is handed
one argument (the call-site check above sees only the other arguments' loans). Written in one
function on a local, the same store is refused where the part is changed, because the local is a
holder of its own loan; through a reference parameter nothing in the callee changes the part, so
the store itself is the error (`ErrorSelfStore`, `loanSelfStore`, from `pwStoreEscapes` and
`pwCallStores`, found by `loanNamedThroughIn`: a loan of a place reached through the stored-into
reference by name, never a caller loan, so a borrow the function was given, or one read out of a
borrow field, still stores). A borrow reached through *another* reference parameter is not this
error: the caller sees it, as the other arguments' loans. One exception keeps two such places
lent to one call apart: a borrow written as an argument (or an auto-borrowed
receiver) is stored only where the place's type can hold a borrow whose target
type is reachable *inside* what it borrows (`itypeMayHoldBorrowInside`: the
type itself, its fields and elements, what it owns through owning references and
pointers; a type either side shows only in part, such as a type parameter, trait,
virtual reference, closure or arena, answers "can hold"; a read-only borrow is
held by no `&mut` slot). Two narrowings, from what can alias (row 1038): a *borrowed* virtual
reference inside what is borrowed (a `&<Fig` field, a list of them) is no storage of it, as a
read-only reference is none (a copy carries the loans it holds), so it no longer makes the
answer "can hold"; and a borrowed `&<Fig` slot holds a borrow of a part only where some type
reached may be viewed as `Fig` (`insideMayView`: has its fields and a method for each abstract
one), so a scratch with no implementer in it takes no borrow of itself into a `&mut Array[&<Fig]`
handed beside it. A trait with no required member is viewed by any struct, and stays "can hold".
A `str` is bytes, so a `&str` slot holds a borrow of
anything with `u8`s inside (a `String`'s, a `List[u8]`'s, an array's), as a
`&Array[u8]` slot does; and a borrowed type written structurally (a reference,
a tuple, a pointer: the `&str` of a `&&str` slot) is matched by its parts,
whatever its permission and lifetime. The path walk matches `str` and `u8` the same way
(`pwReachMatch`), except where a yes lets a downcast's borrow leave the function
(`PwReach.offered`): what a trait offers there is the type its signature names. Of the
trait objects one walk meets, the loan is marked with the first that names a target, ahead
of one met earlier that hands it only by that match (`handedmatched`). The walk inside what is borrowed does not descend
through a shared borrow found there: `&held` for a `held: &Shape` is no borrow
of the `Shape`, whose loans a copy of `held` carries by itself (a writable or
lock reference is still descended). A reference passed by its name, which the
call reborrows (`f(a)` for `a: &mut L`), is a lend site typed as the reborrow
written out (`f(&mut *a)`), so the two get the same answer. A borrow converted
or cast to a raw pointer carries no loan of the place it points at, only what
that place holds (`pwPointerOf`): raw pointers carry no lifetime, and a store
through one is checked by the place's type. So `arrive(&mut world, &mut all, name)` leaves `world`,
which holds `&str` and handles, holding nothing of `all`, a `List[Ref[Creature]]`
with no `str` inside, and each is free while the other is used; `put(&mut h, &mut l)`
with `h` holding a `&Pt` and `l` a `List[Pt]` is not (`&l[0]` is a `&Pt`: the old
test asked only of `l`'s own type, Bug 77). Calls only (not the struct-literal
join), and not where another argument is a writable borrow of an arena. A
parameter declared `&` is no store target when the pointee cannot change through
a shared view (`itypeMayMutateShared`), whatever the argument written.

**A store through a parameter outlives the function** (`pwHandedBack`, `loanHandedBack`). The
caller reads what was stored after the function ends, so a borrow stored there is live until
control returns, whether or not the body names the parameter again: a change that would leave it
dangling is refused at the change, as if the parameter were used at the end (`*out =
Some(&(*a)[0]); *a = List[i32]();`, the same through a local reborrow `let r = &mut *out`, a
call that stores, or a method storing into `self`). What was stored past a parameter's own
storage is kept as it is stored (`PathVar.handed`, noted by `pwStoreInto` and `pwStoreLands`
where the parameter's reference may point beyond the function: one given a local's place hands
nothing back), and at each `return` and each generator's `yield` (the caller may drop the generator
there) the parameter's pending conflicts with one of those loans fire. A store into a by-value
parameter's own field is the function's own, and one into a local that reaches no parameter is
followed by that local's uses alone. Like a store's loans, what was stored accumulates: storing
`None` over the borrow does not end it, as it does not for a later use in the body.

**Calls** (`pwCall`). A borrow a call returns, or a value that may hold one,
carries the loans of every argument: Cone's rule for a signature without
lifetime annotations is that every borrowed reference in it shares one
lifetime (`mem-lifetimes.html`), which `fnCallFinalizeArgs` already applies to the
result's scope. So a borrow a method returns keeps its receiver loaned while
it is used, the Rust way — the loan is the receiver's own: `list[0usize]`'s
`&list`, read-only, lets `list` be read but not pushed onto; a method taking
`self: &mut` and returning a borrow freezes its receiver entirely. A receiver
taken by reference is a loan whether the call borrows it (`list.push(x)` is
`(&mut list).push(x)`, the borrow injected) or it is handed a reference (`r.push(x)`
for `r: &uni List` reborrows `*r`, with the permission the method declares for
`self`), or is an owner type check lent to a `self: &` or `self: &mut` method (a
`Uni[R]`, or a `Uni[App]` dispatched through: the recast `pwOwnedLent` reads,
a loan of `*a` reached as its owner reaches it, so `a.absorb(a)` moving `a`
conflicts) (`pwReceiver`). A message names the method: "'list' is borrowed (by
'[]' at 5:15)".

**Named lifetimes.** Where the callee's signature names lifetimes
(`FnSigNode.lifenamed`, `pwNamedSig`; a struct's `Self` naming its own counts),
"every argument" narrows by part (`pwArgCarries`, from `lifeCarry`): all of an
argument whose parameter's own lifetime flows to one the result holds, by the
signature's order; only what its reference points at holds, where only that
flows -- its far loans, not one only near, which is exactly where it points
(the borrow it is written as, a parameter's own caller loan, the local a
variable handed as the argument borrows), so each reference layer's lifetime
governs what is read through it -- and of a struct declaring lifetimes only
the slots that flow, and what has no tag; or nothing. `pick(a &i64, b &'b i64) &i64`
keeps `a`'s source frozen while its result is used, and `b`'s free; `c.next()`
for `next(self: &mut) Option[&'a R]` in `Cursor['a]` keeps what `c` holds, not
`c`. A store through a writable argument takes of the others what flows to
what it points at (`pwCallStores`), and an argument for a `'static` parameter
may carry no loan but of a global (`pwStaticArgs`), nor, for a part a type
parameter's `'static` bound makes global, its near loans (a reference's own
part), its far ones (what it holds) or all of them (a value passed by value),
nor, for a parameter `&<Trait + 'static`, its far ones (`loanNotBoundIn`):
`ErrorLifetimeBound`. A bound of any other lifetime the call does not check
by name -- the name is the callee's -- but carries: an instance's order holds
`'+T >= 'a`, so an argument for `T` is carried wherever `'a` flows, and a
borrow too short for where it went is refused where it is used, as any
carried loan is. In the function whose
signature names them, a returned value may carry a caller loan only where its
part's lifetimes flow to one the result holds (`loanCallerApart`), and a value
stored where a reference points, or handed to a call that may store it there,
one only where the place the reference's caller loan stands for holds one its
part flows to -- for a field of a struct declaring lifetimes, one of that
field's, and for a part of the same parameter moved within it to a field not
known, every one (`loanStoredApart`, from `pwStoreEscapes` and
`pwCallStores`): `ErrorEscape` or `ErrorCallEscape` (`loanApart`, which tells one
fault once: a closure's body is walked again as a function of its own, a
generation later, with fresh nodes and loan numbers, so it also keys a fault on
its source position, how it escaped and the borrow and variable it names). Both sides
read the parts the same way, so what a callee is held to is exactly what its
callers assume. Two names flow only where they are one, or the signature's
`where` clause orders them (`'a >= 'b`, `'a == 'b`, transitively;
`FnSigNode.lifeorder`), or a struct a parameter or the result uses orders
them in its own, or a type in the signature implies it: a borrow of a value
holding lifetimes cannot outlast them, so `&'a Pair['b]` and `&'a &'b T`
order `'b >= 'a`, and `self: &` in a struct declaring `'a` orders `'a` over
the unnamed lifetime, which is a name like any other there (Rust's implied
bounds; `lifeSigCheck`, `lifeImplied`), or a type parameter's lifetime bound
says it: `T + 'a` is the pair `'+T >= 'a`, `'+T` the one name every borrow of
`T`'s argument takes in the instance (`lifeRenamed`; ir/types/lifetime.h,
"Lifetime bounds"). Every type parameter of a function, struct or enum takes such a
name, `'+T`, whether or not it is bounded, so what a `T` holds is of a lifetime
of its own that the signature orders: `viaLocal[T](dst: &mut &R, x: T)` storing
`x` is refused in its body (write `T + 'a`). A trait bound ties the parameter to
its trait's arguments (`I: Iterator[T]`: `'+I >= '+T`'s lifetimes and `'+T >=
'+I`), and each instance adds `unnamed >= '+X` where the argument's method that
meets the bound lends by its own reference to its result (`lifeInstanceLend`:
a list's cursor does not, a lending one does), so chains over lending cursors
give items borrowing the chain and chains over ordinary cursors do not. A
parameter bounded by a function signature, or a closure argument, stays erased:
the captures take the name of the reference that reaches them. What a callable
bound's result holds (`U` in `F: fn(x: T) U`) is asked of the argument's own
signature, once per instance (`lifeLendWhere`): `'+T >= '+U` where it lets that
input flow to its result (`pick`'s does, a function returning a global does not),
and `unnamed >= '+U` where its `()` lends by its own reference, or, for a
callable handed to the call itself (a function's or method's own parameter), by
what it holds: a captured borrow, or one in a field. A callable kept in a value of a
generic type (a cursor adapter's `f`) is reached through that value's reference, whose
lifetime is the unnamed one too, so only its own reference is asked of it. A
signature that cannot be read is taken to do both. So a type worked out from a
callable's result (`Option.map`, `andThen`, `List`'s cursor, a free generic)
carries what that result borrows. The bound's own signature carries `'+T >= '+U`
only so that a function meeting it may hand back what an input lends; a `T` that
is a trait's own is erased to an unnamed borrow in the instance, so the meet is
checked against a copy that names that parameter again (`lifeBoundSigNamed`), where a
parameter the bound writes as `&P` stays unnamed and may not flow. A function
given by name is borrowed, `&pick`, before it is bound (`genericBorrowFnName`).
A struct that
writes a reference with no name in a field (`v: &T`, or `info: Info` where `Info`
does) holds the signature's unnamed lifetime beside `'+T` wherever its use stands
in a signature (`lifeGatherUse`, `lifeStructWritesUnnamed`): asked of the struct
as declared, because a field `p: T` writes none, though `T = &str` makes it a
reference, and that one is `'+T`. A lookup in a small order, no solver, and nothing else
inferred. Both sides read one order, so a bound the callee relies on is one
its callers carry loans by.

**An element reference's loans** (`pwCall`, after the carry; row 1153). The
call's result ends in `pathSetUnsure`: a loan the call may have made far as
well, since a borrow the call returns may point at what an argument holds as
well as at the argument. For an index call (`ls[i]`, `&mut ls[i]`: the
receiver's `[]` or `&[]`, a borrowed reference as the element type) that made
every loan of the result far too, and a method called on the element
(`ls[i].next()`, whose signature names `'a`, the element's own lifetime, and
so carries only far loans of its receiver, made near) was handed the loans of
the receiver as what the element holds: the loan the index call lent, and,
where the receiver was reached through a reference (`self.stack[i]`), the
borrow the caller lent through `self`. Both are where the reference points,
not what the element holds, and `Walk.step`'s `stack[top].next()` was refused
(1064) for it. So the loans of the result that are near only, untagged, from
the receiver (`pwArgCarriesTo`'s `fromrecv`) and not carried by another
argument (`beforerecv`) stay near only; everything else is made unsure as
before. This is the lifetime invariant read from both sides (doc/design/
references-and-regions.md): each reference layer's lifetime governs only what
is read through it, and what the elements hold stays far. It holds only where
the call cannot have put a loan of the receiver anywhere else, `storing == 0`
(not even bit 0, the receiver: `[]`(self: &, i, out: &mut Cur) with
`out.r = &nodes[i]` is the case it keeps refused), and a loan it left near
only that a callee did put into the element by another path is refused by
`loanSelfStore` in the callee's own body. The rule is for index calls whose
result is a borrowed reference; a general method's result and `pop` are
unchanged (pop-then-push is Question 58's per-function summaries). Tests:
`test/cases/lifetime/lifetime_free_elem_*`.

*With row 1042's reach loans* (`pwReachShared`, `pwReachOwned`): the `&[]` call
makes a second near loan beside the receiver's, of what the list's interior
holds, fresh from this call and from the receiver (argument 0), so `pwCall`
collects those added for argument 0 of a method as `reachrecv`, and the near
filter accepts `fromrecv` or `reachrecv`; without it they went far and
`.get()` carried them (1064 in `lifetime_free_elem_named_ok`). And the
element's `&mut self` method (`stack[top].next()`) is asked of its own
receiver's loan by `pwShapeCall`: the holder rule (`pwOwnHolder`, `ArgHeldOwn`)
now runs for a method receiver that is a call's result (a temporary reference
made for this call), when the receiver's referent is the container the view
is of. "Held elsewhere" (`loanShapeHeldElsewhereBut`) leaves out the receiver
operand's own flight and its yield stand-in (`pwYieldStandIn`).

*Row 1164 (a variable that is the argument).* A variable that holds the loan
and is itself the argument (`let c = &mut stack[top]; c.next()`,
`attach(e, &mut keys, v)`) is the call's own argument as `&mut stack[top]`
would be: `pwOwnHolder` takes `argvar`, the variable the argument names
(non-convert casts stripped), and leaves it out of "held elsewhere" (its
flight is excluded through `recvop`, now the name node for a named receiver,
so the closure shortcut applies to it too); it reports through `viavar` that
the variable did hold the loan. Any other holder (a second variable, a struct
or closure holding it, a second argument in flight) still counts and refuses.
The variable itself stays the one observer after the call, and the last-use
check is the existing pending conflict: when the call is refused only because
of `ArgHeldOwn` and `viavar` is set, `pwShapeCall` asks `reshapeCall` again
without that note and, if it answers yes, pends the conflict on the holders
(`loanShapePend`, `pendonly`) instead of firing it now. A later use of the
variable then fires 1339 at the call ("used again at ..."), path-sensitive,
loop-aware, and dropped when the variable is reassigned or dies; no later use,
nothing fires. Reading the variable after the call is probably safe too (the
callee reshapes only below the referent) but stays refused; widening it is a
separate decision. A `&mut` parameter holds only the caller's borrow, not a
marked loan, so it is never asked. Tests: `lifetime_holder_var_last_use_ok`,
`lifetime_holder_var_used_again_refused`, `lifetime_holder_var_param_ok`,
`lifetime_free_elem_recv_holder_refused` (`named` accepted, `twice` first call
refused).

*Row 1168 (the shortcut's soundness).* `pwOwnHolder` first accepted a receiver
whose referent has the container's own type by comparing types alone. A
recursive type (`struct Node { kids: List[Node]; }`, `kidsOf(r, 0).clear()`)
has an inner value of the container's type that is not the container, and the
callee may free the outer one from within: a finalizer of an element clearing
the outer list through an `Rc` made `List[Node].finalizeAll` read a block
already freed (ASan heap-use-after-free, 5 of 5; `build\probes\pf2.cone`, the
same program without the clear is clean 5 of 5). The shortcut now fires only
when the read-only closure of the referent (`pwClosureBy` with `readrefs`)
finds no write-capable path. Why that is sound: ownership by value is a tree,
so what the callee frees through the receiver lies below the referent, and the
outer container, which sits above it, can be reached from the referent only
through some path that is not by value. A `&` cannot write, so a path through
one is followed (to its pointee, walked in its turn) and costs nothing, which
is `ListIter` holding a `&List` (`lifetime_free_elem_named_ok`). Every other
path may write or lead anywhere and counts as write-capable: `&mut`, `&uni`, a
lock, a virtual reference, a raw pointer outside the collections' own blocks,
an `Rc` (a pointer field) and an open trait. A referent holding one falls to the
ordinary container-in-closure test (`pwValueClosure`), which refuses it when
the container is in the closure. The `&mut` case is conservative: a type cannot
tell an unrelated list behind a `&mut` from the outer one. Test:
`lifetime_free_elem_recv_recursive_refused` (`Rc`, virtual and `&mut` fields
refused, 3 diagnostics; a `&` field and a plain recursive node accepted).

**`'static` borrows.** A `'static` borrow lends nothing of a caller's, of a
local or of what a reference points at, at whatever depth of a type it sits
(a `&'static str` field, an `Option` of a struct holding one). So every
question a signature is asked of what a type holds -- what the result may
carry, what a parameter lends beyond its own reference, what may be stored
where it points -- reads `itypeCarriesEndingBorrow`, which passes a
`'static` borrow as it passes a key or a function's (`lifeGather`,
`lifeHeld`, `lifeParmStores`, `lifeRenamed`). That holds only because a
place whose type holds borrows but only `'static` ones takes only a global's
borrow wherever it is given a value, as a `'static` parameter does
(`pwStaticOnly`): each field of a struct or variant literal (`H(&v)`,
`Some(h)`, at any depth, since each level is a literal of its own), each
store (`h.r = &v`, through a reference, by a swap; `pwStoreEscapes`) and each
local's initializer. A value carrying a loan that is not global
(`loanNotGlobalIn`: a caller loan, or one of the function's own storage) is
refused at the value put in (`ErrorEscape`, `loanNotGlobalStatic`, which
gives the spelling for a struct holding a borrow that ends,
`struct H['a] { r: &'a ...; }`), and the loans refused are dropped from what
it carries, so no enclosing literal or later store reports them again. A
type reaching a raw pointer by value or through an owning reference is not
asked whole (`pwReachesPtr`): a pointer's loans are its own, of what it was
made from; its `'static` fields are asked where each is given a value. By the
same invariant a name read whose type holds only `'static` borrows carries only
the loans rooted at a global (`pwGlobalRead`, in `pwValue`'s read): a
`Result[&Array[u8], DataError]` whose `Ok` arm borrowed a local still hands on
its narrowed `Err(e)` payload. A
function whose only such literal hands its value straight to a call holds
nothing else that gates it, so the literal is a trigger
(`FlowGateStatic`). Whether a value a body makes holds loans is still
`itypeCarriesBorrow`. Unnamed signatures too: the result of a call whose
type holds a borrow but none that ends carries of its arguments, the
receiver included, only the loans rooted at a global (`pwCall`'s
`globalonly`, `pwArgCarriesTo`, `loanOfGlobal`), so a global stays frozen
while it is used; and a `&mut` argument to such a type, with no writable
borrow past it, takes of the others only those (`pwCallStores`). The callee
is held to the same: naming no lifetimes, it may return no caller loan in a
result of such a type, nor store one where a parameter points at one. These
are not separate checks: an elided signature's borrows are its one unnamed
lifetime, a name like any other, and the walk that holds a named signature
(`loanCallerApart` for a return, `loanStoredApart` from `pwStoreApart` for a
store) refuses both: `ErrorEscape` or `ErrorCallEscape` (`loanApart`).

A value returned, or stored through `*p`, where the type the function's own
names give that place is a virtual reference bounded by `'a`
(`&<Trait + 'a`, `RefNode.bound`), must point at a value holding only
borrows lasting `'a` (`pwBoundHolds`). Made a virtual reference there, from
a reference to a concrete type (the coercion's `CastNode`), it may hold in
its far loans no loan of the function's own storage, and of what the caller
lent only a part whose lifetimes the order says outlast `'a`
(`loanNotBoundIn`, `lifePartOutlives`; `loanNotBound`). A parameter that is a
virtual reference already is vouched for by its type: its own bound, or with
none its own lifetime (Rust's default for `&'r dyn Trait`), must outlast `'a`
(`lifeVirtOutlives`). Both are `ErrorLifetimeBound`. Far loans are exact only
for a reference made here: one read out of a struct's field is not asked;
nor is a store into a field, whose bound is in the struct's names, which a
store through a parameter would have to map through the struct's use (not
built). What such a value carries the walk still tracks as loans, as it does
without a bound. The bound adds `'a` to what the type holds
(`lifeGather`), so wherever it is read back out, its loans are carried where
an `'a` borrow's are, and `'a >= 'r` to the order of a signature naming
`&<'r Trait + 'a` (`lifeImplied`).

An owning virtual reference (`Uni[Trait]`, `Rc[Trait]`, `Arc[Trait]`) takes
no bound and names no lifetime, so it carries no borrow (`itypeCarriesBorrow`
answers for its trait) and no holder follows what its value holds: it is
bounded by `'static`, Rust's `Box<dyn Trait>`. Wherever a value is made one,
the conversion (a `CastNode` with `FlagConvert` that `flowCastCarries`) may
hold, near or far, no loan of the function's own storage, and of what the
caller lent only a part the order says outlasts `'static` (a `'static`
bounded type parameter's): `loanNotStaticIn`, reported by `loanNotBoxable`
as `ErrorLifetimeBound`. A borrow of a global is no loan to refuse.

A container may declare that its element borrows need no loan on it, with a
marker trait [Jon 26 Sep; names provisional] its `StructNode.lends` records:
`NoLoanMut` (any borrow a method returns; the arena, whose allocations are
fresh and never moved) or `NoLoanRead` (a read-only one). The result then
carries only a *pin* of the receiver's place — it may not be moved, replaced
or ended while the result is used — and a second `a.alloc(v)` is no conflict.
A borrow of a `NoLoanMut` container itself is held as one through a shared
path is (`pwLend`): it keeps the container alive and promises no more, so two
`&mut a` may live at once and `a.alloc(Spawner(2, &mut a))` is one call. The
arena holds what is stored in it through raw memory its fields do not show,
and reads it only when it finalizes it. So a by-value argument to a method of a
`NoLoanMut` receiver is a *store into the arena* where the value's death may
read a borrow it holds (`itypeDropReadsBorrow`, which answers yes for a type it
cannot see all of). A value is by-value when its parameter is not a borrow
(`pwParmBorrowed`: region `borrowRef`): `value: T` instanced with an owning
reference (`Uni[X]`, `Rc[mut, X]`, `Arc`) is one, since the arena owns and
finalizes it (row 1203; it was taken for a borrow and no store was recorded).
This holds wherever the receiver was reached (a local, a `&mut`
parameter, a struct's field, a closure's capture, `new a[T](...)`):
`pwCallStores`, with the receiver as the only place (`arenaplace`). Any other
value is no store: the handle `alloc` returns carries its borrows, as any
result does, and a local that dies before the handle's last use is
`ErrorFrozen`. A body may store such a value into an arena only
what outlives it: a global, what the arena already owns, and, for an arena
local to the body, locals declared before it (the arena variable is a holder,
and its death reads what it holds, `itypeDropReadsBorrow`, so a local declared
after it is `ErrorFrozen`). Reached through a reference, it takes of the
caller's loans only the reference's own parameter's (`loanArenaApart`: Bug 48's
exception, the stored loan and the place are one parameter that points at a
`NoLoanMut` container); a borrow from another parameter, a second arena's
node included, is `ErrorCallEscape`, even under one lifetime name. A later
store through a node `alloc` returned (`f.p = Some(x)`) takes the same where
the arena is a caller's and a body would otherwise see no ordering: the
function names no lifetime, or the arena was reached through a struct's field
(`loanArenaNodeBarred`, from `pwStoreApart`). The field route is seen by the
pin an arena's method made of its receiver's place in the body, or, where a
helper made the node and left no pin, by a far caller loan of a parameter whose
type holds an arena in a field. The second is asked only of a reference not
reached from a parameter that is not assignable (`let`) by field steps and
dereferences alone: such a path lands only in a place the parameter's type
shows, which the caller's check refuses (`ErrorCallEscape` at the call); the
arena hides a node only from a reference that came out of a call, held in a
local or in a `var` parameter given one (`pwByParm`). A local copy of such a parameter
(`let s2 = s;`) is not told apart from that, so a store through it of another
parameter's borrow, into a struct holding an arena, is refused though it lands
in no arena node. Where the arena is
`ar: &'a mut Arena`, such a node takes what is named `'a` as well
(`loanStoredApart`): a finalizer elsewhere in the arena may reach the node, and
the body cannot know, so each call of that function counts as a store into the
arena at the caller (`pwCallStores`, `arenaparm`) and the arena's death is
checked against the argument. Other stores are checked in the body, so a caller
trusts the signature: a free function handed a `&mut Arena` with no lifetime
named on it is no store at its caller. A function whose result goes
back into the arena, in a value whose death reads a borrow, names which
parameter the result comes from (`ar: &'a mut Arena` and `&'a mut Node['a]`,
the node type naming `'a` too: unnamed, a result's held part may come from an
unnamed parameter and the store is refused, the message saying to name which
parameter). A raw pointer in a stored value is outside this rule, as it is
everywhere: nothing is tracked through one, and `trust` vouches for what it
reaches. Only a reference to the
arena made by a cast from a raw pointer is trusted: the cast leaves it no
loan, so it carries none but what was stored through it (`loanArenaChecked`),
and its stores are unseen. A loan a caller lent through the parameter the arena
was reached by (`self.h.ar` holds `self`'s) makes the store checked even where
the stored value carries that same loan (`&self.n`). The one such site is `DynArena.alloc`, trusted on the key rule (`WI/trust.md`;
every route into `alloc` meets ErrorKeyBorrow, the `lifetime_arena_key_*`
tests). Any other reference whose origin the walk cannot place (an arena
reached through a method's result) may point anywhere, so no local's borrow is
stored in it. A value and the receiver reached by one path (`home.alloc(Chain(
n + 1, home))`: `pwStoredOnlyBy`, the same field path, nothing between that
assigns or calls) stays in its arena; a copy of the path in another variable,
or a second arena's path, is not exempt. A type that holds no
borrow anywhere (`itypeHoldsNoBorrow`) is no place a borrow lands in
(`loanStoredApart`). The third marker, `ShapeChanging` (`List`, `Deque`, `String`, `Dict`, `Pool`), makes a
borrow its method returns freeze a shared receiver path too (`loanFreezeShared`,
called from `pwCall`): see "What is not held". A type need not declare it: the
compiler finds a type shape-changing from its methods (`shapeinfer.c`, "Which
types change shape" below), and `shapeChanging` answers for both.

**In flight.** A call's arguments are walked in order (where an `await` cuts
them, in the order "A seam" gives), each one's loans pushed
*in flight* (`loanFlightPush`) until the call is made; so are a tuple, struct
or array literal's elements until it is built. That value is certainly used,
so an access conflicting with a loan in flight is reported at once
(`loanFlightAccess`), not left pending: `f(&mut v, v.len())` is refused at
`v`. A slice's elements are not told apart (every index is one step,
`PlaceStepElem`, whatever its value), so a `&uni` of an element or a sub-slice
beside any other borrow of the same slice in one call is refused, `f(&uni s[0],
&uni s[1])` and two ranges that do not overlap included; only distinct fields
are apart (`placeOverlaps`). So an argument whose *value* is a borrow into a
source's contents -- a view, an element borrow, a call or literal returning one
(`first(s.view())`, `H(b.view())`) -- freezes that source through the later
arguments and the call, exactly as a `let` holding it would:
`both(s.view(), &mut s)` and `two(first(&mut b), &mut b)` are refused at the
later argument (`collection_flow_args_borrow`), since the callee could grow the
source through its `&mut` parameter and then read through the other, which it
cannot know points into what it grew. The freeze follows the value, not every
borrow made computing it: `both(len(s.view()), &mut s)` passes a number. The
other order, `both2(&mut s, s.view())`, is the shape check's (below). Two
borrows of the *whole* source, `two(&mut b, &mut b)` or `both(&s, &mut s)`, are
not refused: a `&mut` of a shared path, or of a place reached as `uni`, is an
alias loan, which meets no `&mut`, and a `&` beside a `&mut` of one local in one
call is an alias loan too (`loanFlightOwnRo`). That is safe because both point at
the collection itself, never into its storage, and the callee treats every
reference parameter as a path other references share: a borrow it takes into
what one parameter reaches is refused across a call that could grow what another
reaches (`ErrorShapeReshape`, `collection_flow_args_borrow_callee`). Held in a
`let` first, `let r = &s; both(r, &mut s)` is refused all the same: the call form
is the lenient one. A method receiver's mutable borrow is **two-phase** (Rust's RFC 2025):
*reserved* while the arguments are walked, it accesses its place as a
read-only borrow would and meets their accesses as one, so `v.push(v.len())`
compiles and `v.push(takeLast(&mut v))` does not; then *activated* at the
call, where it is checked against what every other argument carries
(`loanFlightActivate`) and then accessed as what it is, against the loans
still held — so a holder whose last use is an argument (`let last = v[0];
v.push(*last)`) is dead by then. An explicit `(&mut v).m(…)` is a receiver too,
and two-phase with it, a leniency beyond Rust's.

**Two ways to what a `uni` reaches.** A callee is checked believing that what a
`&uni` parameter points at, and what a `&uni` it reads through another parameter
reaches, nothing else reaches (it may swap that `&uni` out through a `&mut`
parameter and hold it beside another), and that nothing writes what an `&imm`
parameter reaches. So a call is refused where two of its arguments would make
that false (`pwArgsTwice`, `loanArgsTwice`; `ErrorFrozen`). It is asked of the
arguments' loan sets once all are walked, and only where a parameter's type is
or reaches a `uni` borrowed reference (`pwWays`), and both parameters may write
or one may and the other is `&imm`, written or by default: the near loans of a
`&uni` argument, or the far loans of one pointing at a `&uni`, may not be among
what the other argument carries (`g(&mut r, &mut *r)`, `f(&uni *r, &mut r)`,
`f(x, &mut r)` after `x = &uni *r`), nor may the other borrow through a
reference at a place such an argument points at. Left alone: two ways to the
same reference (`g(&mut r, &mut r)`, `loanArgsSameWay`), two reborrows of
different fields of one root, and a `&` beside the way that writes, which
promises nothing (the callee's own check refuses a body relying on more).

*Ways held where the type does not say (row 1059).* A closure, a `&<Trait` object or a
struct behind a reference holds borrows its type does not show, so `pwWays` of the type is
no answer for it. The caller sees them in the loans an argument carries: `loanArgHeld`
reads each loan (`loanHeldWay`: `Loan.writes`/`Loan.imm`, a reborrow through a reference
is `PwWayHolds`, a closure's own capture of a variable whose type holds a `&uni` is a
writer of what it points at, `Writes|Beyond|Holds`, even where its body only reads) and
adds the bits to the argument's `ways`; for a borrowed reference only its far loans count,
its near ones being what its type says. The function value called (`fnholds`) is one more
argument (`LoanArgFn`), so `c(&imm *r)` with `c` capturing `r` is refused. `PwWayHolds`
lets `loanArgsThrough` look at the held argument's far loans (`c13`, `w9`). One argument
holding both its own borrow of `r` and another through `*r` (`loanArgHoldsTwo`) is
refused at the call with its own message, whatever else is passed: the callee may use
either route. A reborrow taken through a holder (`W(&mut *w.m)`, `w` holding `&mut *r`; also
an `Rc[mut]`, a list element, an `Rc` in a struct) is placed on the holder variable, so
`loanArgsThrough` also reads the loans that variable's own `holds` carry (row 1252).
Rc, list-element, returned and factory-built holders were already refused (row 1252 probes).

*Two fields of one local told apart (row 1046).* A local holds one set of loans
for all its fields, so `bm(&mut t.x, &mut *t.y)` for `t: Twice` (two `&uni`
fields) carried the same loans in both arguments and was refused as two ways.
`loanArgsFields` runs first in `loanArgsTwice` and excuses the pair (returns 0,
no refusal) when `loanArgOwn` finds one near loan of each argument on `t`
itself (every other loan in the set a caller's, or one `t` holds), the two
arguments place different fields (`loanPlaceField`: the first step of the path
borrowed, or, for a dereference, of the path the reference was read from, which
is `Place.via`, set in `pwRefTarget` where a deref'd `Place` otherwise loses its
steps), and `pwFieldsApart` agrees: `t` is a plain struct (no enum, no tuple)
whose `pwWays` has no `PwWayBeyond`, so every `&uni` it holds is held by value
as a field of its own and no other field reaches what it points at; the whole
beside a field is excused only where that field holds no `&uni`. A loan on `t`
that `t` holds (a field borrowed into another) is refused, by both `loanArgOwn`
and a check of `t.holds` in `loanArgsFields` (either alone is enough; the
mutants of one survive, of both fail `ref_flow_fields_apart`). Only the first
field step counts: `t.a.x` beside `t.a.y` stays refused. A call that may have
stored one borrow into another (a callee with elided lifetimes may do
`*a = &uni **b`) leaves a loan on `t` in `t`'s holds, so after it the fields
are no longer told apart, and `two(&mut t.x, &mut t.y)` followed by
`bm(&mut t.x, &mut *t.y)` is refused (the tests lend each struct in one call).
A struct passed by value is a local of the callee, and is told apart the same
way.

**How long: the last use, found forward.** At an access that conflicts with a
loan, each holder that may hold the loan on this path gets a *pending conflict*
(`loanAccess`; `Loan.mayhold` lists who to ask). It is not reported yet: the
holder may never be used again. A *use* of a holder — any name use of it but as
the whole target of an assignment or swap — fires the pending conflicts it
carries (`loanUse`): that is the error, `ErrorFrozen`, reported at the access,
naming the borrow and the use. Reassigning the holder whole, or its dying,
drops them, because it was dead at the access. So a pending conflict fires
exactly when a path runs from the access to a use of the holder without
reassigning it, which is what "the holder is live at the access" means. Each
access is reported once, however many loans it conflicts with.

**Paths.** The state — per variable, the loans it may hold and the pending
conflicts a use of it fires (`PathVar`) — is one current state and an undo log
(`pathSetFacts`, `pathRollback`). A fork remembers the log's position; each
arm's end takes what the arm changed (`pathDelta`) and rolls back; the join sets
each fact any arm changed to the union over the arms (`pathJoin`), an arm that
did not change it contributing its value at the fork, so a join costs what the
arms changed rather than the state's size. An `if`'s branches are paths from
the state its conditions leave, a missing `else` a path of its own; a `&&`'s
or `||`'s right operand is an arm; a `break` or `continue` ends the blocks it
leaves and deposits its path with the block it names (`pwJump`), and a block
joins its fall-through end with every `break` that left it; a `return` ends
every scope of the function, as a jump ends the blocks it leaves, and then the
path. A path that jumped away contributes nothing where it would have fallen
through.

**Loops.** A loop body is walked from the state at its head; the paths back to
the head — its end, each `continue` — join into it, and if that added anything
the body is walked again from the grown head. `pathJoin` unions each changed
fact with the head's own, so facts only grow, and they are drawn from a finite
set (loans and pending conflicts are each made once per site or key, a state is
a few bits): the walk ends when a walk finds nothing new, nearly always the
second. A reference rotated through k variables takes k+1 walks, one step of
the chain a walk. An error fires on whichever walk first meets it, once. A loop
that would need more than `PathLoopCap` (24) walks is refused with
`ErrorLoopTangled` (`pwLoopRefuse`): no holder is widened, no set stands for "any
loan", and the function's walk stops there (`pwRefused`: no statement, value or
scope end after it is walked, so nothing is judged from half-walked state). In a
generic function the loop is walked for each type it is made for, so the
refusal is reported at the loop with the instantiation named. The paths out
are its `break`s. `-V 2` prints
`Path walk: F functions (L for loans), L loops, W walked again, most walks of one loop M`
(`flowPathPrint`).

**Scope ends.** As a block ends, at its end, at a jump leaving it or at a
`return` (`pwScopeEnd`), its variables die, the last declared first, as their
releases run. A holder dying drops what it was pending on — unless its
finalizer may read a borrow it holds (`itypeDropReadsBorrow`: a type with a
`final` holding a borrow outside a raw pointer, or holding such a value), when
its death is a use first, and fires them (`pwHolderDies`); so is the death of
its old value where it is stored over whole. That is Rust's drop check, with
what a raw pointer reaches — a collection's elements — taken as finalized and
never read, as Rust's `#[may_dangle]` collections promise: a `List[&R]` dies
using nothing, an `H { r &R; fn final … }` uses `r`. Each variable then ends,
an access conflicting with every loan of it: a holder still alive holding one
— declared outside the block, or before the variable in it and so finalized
after it — and used afterwards, is refused. That is the borrow kept past its
source, `{ var a = 1i64; var b: &i64 = &zero; b = &a; r = b } *r`, or `{ var a
= Arena(); h = Holder(a.alloc(v)); } h.r`. A variable's lifetime
follows what it holds now, so the stores themselves are legal, and so is
`r` never used again after `a` ends; this is where a borrow kept past its
source in a variable of the function is refused. A block handing a value on to a holder — its final
expression, or a `break`'s — keeps what that value carries in flight while its
variables end (`pwScopeEndHanding`), so `let h = { let x = ..; H(&x) }`
is refused at `x`. So is a value used where the block stands and handed to no
holder: dereferenced (`&*{ let x = ..; &x }`, `*{ .. }`), reached into
(`{ .. }.n`, a tuple holding it) or taken as an operand. A block whose value
is not used ends in `;` (`ErrorTailOpen`, `FlagTailSemi`) and has none, so
`{ let x = ..; f(&x); }` is a statement like any other. A `try` block's success
has no `;`, so where it stands says it is not used: as a statement, or the last
line of a block ending in `;`, it hands nothing on, by its end or by a `?`
(`pwDiscards`, `PathFrame.dropped`), so `try { var a = r()?; &a };` is accepted.
Not one whose value needs finalizing: that runs after the block's variables end.

**Temporaries.** A temporary at the root of a place — read through (`*mkso()`,
`mk().n`), lent as an owner to a call or a method (`id(mkso())`,
`mkso().me()`) — is a root like a variable: `pwTemp` walks its value and gives
the `TempNode` a stand-in variable (`walkvar`, made once, `PathVar.temp`),
which holds what that value carries if its type can, and which is pushed on a
stack of the temporaries the statements being walked made. Where generation
finalizes them, they end, the newest first (`pwTempsEnd`): at each statement's
end (`pwStmts`), with a `break`'s or a used block's value still in flight;
at an `if` condition's end; at the end of a `&&`'s or `||`'s right operand.
Ending is the access a variable's scope end is, so a holder still holding a
borrow of one and used later is refused at the temporary — `let r =
id(mkso(3)); r.n` is Rust's E0716 — and a block value carrying one is refused
at once. A loan of a stand-in is local, so a `return` or a store away of a
borrow of a temporary (`fn f() &R { mkso() }`) is an escape. A temporary a
variable's initializer extends arrives as a hidden local (`tempLocalName`),
an ordinary variable of its block; the messages name both kinds as
temporaries (`loanTempKind`).

**Escapes.** A loan is *local* when its place is rooted in the function's own
storage — a local, a by-value parameter, what an owner held in one owns —
reached by no dereference of a borrowed reference (`loanIsLocal`). A caller
loan, a loan of a global, and a reborrow through a reference are not: a
reborrow's lifetime is that of the loans the reference held, which come along
with it. So a value's lifetime is the shortest root among its loans, and:
- **a `return`** hands back nothing carrying a local loan, whatever the
  value's type — a struct, an `Option`, an `Rc` owning one, a call result
  carrying a by-value argument's loan, a variable that was given a local's
  borrow (`ErrorEscape`, at the returned expression);
- **a store** into a place that may outlive the function carries no local
  loan (`pwStoreEscapes`, `ErrorEscape`), each side of a swap a store of the
  other's value; nor does what a call may store through a `&mut X` argument,
  or through any writable borrow it reaches from one or from a struct handed
  by value, reaching such a place (`pwCallStores`, `ErrorCallEscape`). A place may
  outlive the function (`pwPlaceOutlives`) when it is rooted at a global, is
  reached through an owner others may own too (`Place.owned`: an `Rc`, whose
  referent anyone holding a copy reaches), or is what a borrowed reference
  points at where that reference may point beyond the function
  (`loanMayPointOut`, asking its near loans, or every loan for a far place):
  at a caller loan, a global, such an owner's referent, or at nothing the walk
  knows of. Where a reference points is not what that place holds: `*p = &s`
  for `p = &mut q`, `q` a local holding the caller's borrow, is a store into
  `q`, the function's own, which then holds `s`'s loan and is held to it as
  any variable is. A store into a place rooted at a global,
  which outlives every caller too, carries no caller loan either (the first
  `loanNotGlobalIn` finds, `ErrorEscape`): no borrow the caller lent, read
  through a parameter (`G = *x` from a `&mut &T`), held by a by-value
  parameter, or carried inside a value (`G = Some[&T](r)`). A `'static`
  parameter holds no caller loan, so its borrow may go there.

Near and far tell where a reference points from what that place holds:
`let q = &mut lh` holds `lh`'s loan near and every loan `lh` holds far, so
`q.r = &x` through a reference to a local struct holding a parameter's borrow
is a store into a local, a list node of its own type included; a reference
that may point at the caller's struct on one path and a local's on another is
not. Where the walk could not tell near from far (a reference a call returned,
or one read through another), a loan is both, and the type is the
fallback: where the reference is read from a variable itself, `Place.referent`
(and `pwStoreTarget`) give the type it points at, and `loanMayBePointee` sets
aside a loan of a struct of another type, and the caller loan of a parameter
that is no reference, which are held inside the place, not the place. What
remains imprecise is only there: such a reference to a local holding the
caller's borrows of its own type is taken to point at the caller's place.

The scope numbers still decide a bare borrowed reference returned or stored
away, and the walk runs only on a function where they found nothing; a store
into a variable's own storage they no longer compare (`assignIsLocalPlace`),
since a variable's lifetime follows what it holds. Nor do they a call that
may store through a writable argument: into a place of the function's own the
walk follows it (`refstore(&mut a, &b)` is legal, and `a` used after `b`'s end
is refused there), and into one that may outlive the function it refuses it at
the call (`pwCallStores`).

**A borrowed variable given more.** A holder of a borrow of a variable's own
storage holds, far, what the variable holds, since a read through it can give any
of that: `pwLend` gives it what is held when the borrow is made, and
`pwLentGains` what is stored into the variable while the borrow is held, whole or
in part, by name, through another reference, by a call or by a swap. So in `var p
= &mut h; h = &b; out = *p`, `out` holds `b`'s loan. It gains and never loses:
`h` pointed back at something longer-lived leaves `p` holding `b`'s loan, so what
`p` reads is judged by the shortest-lived value `h` has held while `p` held the
borrow. A holder whose every borrowed reference points at a value holding no
borrow (`&i64`, an `Option[&i64]` a call returned) can read none of them, and
gains nothing (`pwReadsBorrows`).

A borrow no variable holds yet is such a holder too. A value in the making is on
the flight stack ("In flight", above), and `pwLentGains` gives it what it would
give a variable (`loanFlightGain`), so an access that conflicts with what it was
given is reported at once. Its builder adds what it was given to what it builds
(`loanFlightGained`): a call's arguments and receiver, a literal's elements, an
assignment's or parallel assignment's value while a place is walked or another
element stored, and the reference an index reaches its place by, or the element
borrow already made, while the index is walked. In `p = pick(&mut h, {h = &b;
1})`, `p` holds `b`'s loan. The last three are pushed to be watched only
(`loanFlightPushHeld`): no access is checked against what they held when pushed.

A gain to a value still being built isn't kept per path, so a store on one
branch inside a later argument is seen by its sibling branch: in
`pick(&mut h, if c { h = &y; 1 } else { y = 5; 1 })` the write to `y` is
refused. That is conservative, and taking `let p = &mut h` before the call
avoids it.

**What is not held.** The temporary an operator changing its operand in place
borrows it through (`x += 1` is `{let tmp = &mut x; *tmp = *tmp + 1}`, and
`v <- a, b` appends through one; both named `tempName`) is an access, a write,
and no holder: `k += k` compiles. What is borrowed through it still carries
its loan (`pwVarDcl` keeps it on the temporary, `pwLend` reads it), so
`r = (v <- (1, 2))` holds `v`'s loan. Two things are asked of it as of a
holder, and only where it points into a collection, into what an owner points
at or into an enum's variant (`pwCompoundPlace`; [narrow](../nodes/narrow.md),
"A compound assignment"): whether the right side of the compound assignment
could change that shape or variant before the temporary is written through, and
whether it moves away or replaces what the place was borrowed from by its own
name. So `l[0usize] += grow(&mut l)` is `ErrorShapeReshape`, as
`let p = &mut l[0usize]; let v = grow(&mut l); *p = v` is, and
`l[0usize] += take(l)` is `ErrorFrozen`, as the same through `p` is. Nothing
else is asked of it: a read or a write of the collection there is accepted. A
function whose only such borrow is the temporary has nothing that holds it, so
the gate marks it (`flowGateCompound`, `FlowGateShape` above).

**A compound assignment whose right side moves what it writes into.** A place
reached through any other borrow stays where it is when what was borrowed is
replaced, but a move takes its value away. Its stand-in pends on moves alone
(`PathVar.compound` 2), so `let r = &mut s; r.n += take(s)` is `ErrorFrozen`,
as `r.n = take(s)` is. A place in a variable's own storage, named by the
statement itself (`s.n`, `a[i].n`, `t.1`, `x`, `(&mut s.n)`), is the tree
walk's: `flowAssignValue`, which walks the value of every assignment, refuses
(`ErrorMove`) a right side after which the local the temporary's borrow lies in
stands moved or hollow and did not before: the same answer as
`let v = take(s); s.n += v`. A right side that moves the value and gives the
variable a new one is accepted, as is a move on a path that leaves, and one that
only replaces it (`x += {x = 5; 1}`). The local is found as an index's is
(`flowPlaceLocal`, "An index that moves what it indexes", below). Where the
type declares the operator (`+=`, `<-`) the compound assignment is a call handed
`&mut x`, and the borrow in flight refuses the move as for any argument.

**A place's base, held while its index is made.** Generation takes the address
of what an index picks from before it makes the index (`genlAddr`, and a
reference or slice read first), and uses the element after, so that address is a
borrow in use across the index (an index holding a seam is made first, and holds
nothing). Where an index does more than read, a stand-in holds every near borrow
the base rests on while it is walked: what a call or a name lent it, what an
owner on the way points at, an enum's variant a name is narrowed to
(`pwPlaceRests`, `pwIndexStandIn`; for an element borrowed where it lies, the
borrow already made). Reaching the element is its use: a change of shape or
variant is reported as at any borrow, and so is a mutable borrow, a store, a move
or a replacement of what was borrowed (`ErrorFrozen`). A read or read-only borrow
of it is not (`loanUse`): `l[0].a[l.len()]` is accepted. A place in a variable's
own storage rests on no borrow, so `arr[bump(&mut arr)]` is accepted, as is a
`List`'s own index, a method that reaches the storage after its argument. The
gate marks a function for a lent or owned place indexed so (`flowGateIndex`).

**A value that borrows from itself, lent writably.** A pending conflict fires
at a later use of the holder by name, which a reference to the holder never
shows: `s.held = s.buf.view(); s.m();` lets `m` replace `buf` and read `held`.
So a lend that may write (a `mut` or `uni` borrow, asked of the permission, a
two-phase receiver included) is itself the error where the value there holds a
loan of a part of itself (`loanSelfLent`, from `pwLend`; `ErrorFrozen`). The
part lent must contain the part borrowed, and its type must be able to carry a
borrow: `&mut s.buf` or `&mut s.count` cannot reach `s.held`. Asked too of a
writing reference handed on as it is (`eat(r)`, `let q = r`), whose target may
have come to borrow from itself since, and through a reference the loan was made
through (`r.held = r.buf.view()`). Left to others: an alias loan the shape check
follows (a `mut` view into a collection, an owner or a variant), which it asks of
every call and store, and a far loan, of what a borrow field points at. A field
store ends no loan (`s.held = ""` leaves it held); storing over the whole value
does. A move of the value is refused the same way (`loanSelfMoved`, from
`pwPlaceValue`, `ErrorFrozen`): `var t = s`, a by-value argument, a store into a
struct, array or list, or a part move whose part contains the borrowed place,
since a moved holder keeps a borrow of storage that is no longer its own. The
loan is held per variable, not per field, so a part move that leaves the
borrowed place behind is refused too (over-refusal, accepted). Not asked of a
last-use move (the value dies), a counted type, a reference or pointer (no
storage of its own), or a move through a deref.

**An index that moves what it indexes.** In a variable's own storage nothing is lent,
but moving the variable still takes what its elements own while its address is
already made: `a[take(a)]`, `a` an array of owners, reaches what `take` freed. So
`flowIndexArgs`, which walks the indexes of a place read or borrowed, refuses
(`ErrorMove`) one after which the local the place lies in stands moved or hollow
and did not before: the same answer as `let i = take(a); a[i]`. The local is found
through fields, elements of arrays held by value and the borrows that borrowing an
element makes (`&a[i]` is `(&a)[i]`, which the path walk sees as a place reached
through a reference and asks no drop use of). An index that moves the
value and gives the variable a new one is accepted, as is a move on a path that
leaves. A store's index needs no check here: it is walked before the store asks
about its variable (`assignlvalrtype`).
A swap is held the same way. Generation makes the left side's address, then the
right side's, and only then loads and stores through both (`genlTerm`, `SwapTag`),
so where the right side does more than read, a stand-in holds what the left side
rests on while the right side's place is walked (`pwSwap`; `PathVar.swapped` gives
the messages), and reaching the right side is its use: `n.a <-> x[change(m)]` and
`l[0usize] <-> x[grow(&mut l)]` are refused. All of the right side is covered, not
its indexes alone: a call that returns the place, and an `&[]` that changes shape.
A second element of one `List` (`l[i] <-> l[j]`) is accepted, its mutable borrow
of the list being what `let a = &mut l[i]; let b = &mut l[j]` already allows. What
the right side does is not held against a left side that rests on nothing (a
variable's own storage). The gate marks a function for a swap whose left side is a
lent or owned place and whose right side does more than read (`flowGateSwap`).
Where only the right side holds an `await` it is made first, and the left, a plain
path, changes nothing. With the sides written the other way round, the call in the
left side's index runs before the right side is reached, and nothing is held.
`pwSwap` walks both places, in the order generation makes their addresses, and only
then makes either side's write, drop use and read of what it holds, after the
stand-in has ended. So a borrow the right side's index makes of the left side's
value meets the left side's write, as in the sequential form:
`l <-> ls[{r = &l[0usize]; 0usize}]` is refused while `r` is used later. A borrow
the index is done with is not (`l <-> ls[*r - 1usize]`, `r` into `l` and read no
more). What a side holds is what it holds once both are reached
(`h <-> out[{h = &b; 0usize}]` moves `b`'s borrow into `out`); for a side reached
through a reference, also what the target held when the address was made. A move in
an index is met by the write's drop use, which only the path walk makes. The tree walk
checks the left side's name before the right side's index, so a move on a straight
line passes it: where the left side's root variable stands moved or hollow once both
sides are loaded, `swapFlow` sets `dropgate`, and `l <-> ls[take(l)]` is refused. An
index that moves the value and gives the variable a new one is accepted. An index that
moves what its own side indexes (`x <-> a[take(a)]`) is refused by the index itself
("An index that moves what it indexes", above).
Two reference variables swapped move what each points at to the other name, as `q = p`
does, and are held so. For each side whose type copies a writer (`pwCopiesWriter`: a
reference whose permission writes, or whose pointee holds a borrow of its own, or a value
holding one), `pwSwap` marks the loan as copied (`loanCopied`, as `pwPlaceValue` does for
a copy), so a view taken through the first name is one the shape check holds against a
store through the other: with `p`, `q` locals of type `&mut List`,
`let a = &(*p)[0usize]; p <-> q; *q = List[i32]()` with `a` used later is refused
(`ErrorShapeStore`), as the copy `q = p` is. A side of `&uni` type is also accessed as a
reborrow of what it points at (`AccessBorrowUni` on the place `pwRefTarget` gives, the
place `pwThrough` makes of a dereference): the swap moves it to a new name as `q = p`'s
reborrow does, so a view held through the old name and used after the swap is refused
(`ErrorFrozen`). A side the compiler made (a stand-in) is not marked: no view is held
through it by name. A swap of `&mut` parameters was refused already, by the parameter's
own handling.


A borrow a
call returns carries its receiver's loan as the receiver was reached: through a
shared path (`l: &mut List`, a field of `self`, a `Rc[mut, T]` owner) that loan
only keeps the source alive (`LoanAlias`), so `let e = l[0usize]; m.push(p); e.x`
compiles when `m` is another reference to the same list, and `e` dangles. For
a container that changes shape (it declares `ShapeChanging`, or is found to
be one: `shapeChanging`) the loan the
returned borrow carries, read-only or writing (`l[0usize]`, `&mut l[0usize]`, `l.viewMut()`),
stays an alias loan marked for the shape check (`pwShapeLent`): the path, `l` or
`self.items`, stays readable, lendable and writable, and a change of its shape is what is
refused. Where the check does not follow the loan (the path is reached through a reference
others do not write by: `imm`), a read-only borrow's loan is made a `LoanShared`
one and a writing one a `LoanExcl` one (`loanFreezeShared`, `loanFreezeWritable`): the
path is frozen as a local's is. So
`let e = l[0usize]; l.push(p); e.x`, the
same through a struct wrapping a `List` (`bag.first(); bag.add(p)` through
`bag: &mut Bag`) and
a cursor `var it = dq.items(); dq.push(9); it.next()` are refused, as are a push
while `let s = l.viewMut()` or `let e = &mut l[0usize]` is held (by the shape check:
`ErrorShapeReshape`, the path itself staying readable and lendable), and a call
that returns nothing the receiver lent (`self.fill(self.roomFor(h), …)`)
freezes nothing. That is part (a) of the rule for a shape-changing container —
a borrow into it through a shared path is allowed, and refused only if something
could reshape it while the borrow is used: a change through the same name. Part
(b), a change through another name or a call that might make one, is "A change
through another name" below. Refusing every element
borrow through a shared path would refuse ordinary code — reading a
`List[String]` element through a `&List` parameter, a method reading its own
`self` list field — so (b) is a rule on the change, not a refusal of the
borrow. `collection_flow_freeze_shared` pins the frozen path, and `mem-borrowing.html`
each shape. A
borrow of the container itself that is not a method's returned borrow
(`let r = &mut *l`) is not frozen, and needs no freeze: it points at the
container's header, which a push through `l` updates in place, not into the
storage block a push may move.

**Its state** is file-static, as the variable stack is, and safe for the same
reason: flow never runs re-entrantly (`flowPathWalk` refuses to). The buffers
come from the compiler's arena, small at first, and are kept from one walk to
the next; a variable's index is `VarDclNode.flowindex` for the length of a walk.

### Which types change shape

`pwCall` freezes a shared receiver path when `shapeChanging` says the receiver's
type changes shape (`shapeinfer.c`): it declares `ShapeChanging`, or the
compiler finds it so from its methods. A type declaring `NoLoanMut` or
`NoLoanRead` is never found so; it said what its borrows cost. Found so, for
a struct, means **both** hold of its methods (`siInferStruct`):

- one with a writable `self` (not an `init`, a `final` or a drop) *writes
  storage*, in its body or in anything it calls: an assignment, swap or
  operator-assignment to a place of `*self` reached by field steps and
  by-value array elements that holds a raw pointer or an owning reference by
  containment (`siHoldsStorage`), or to the whole of `*self`; or it hands
  storage read from `*self` (or from a local that copied it) to a callee the
  compiler cannot read; or it lends a place of `*self` writable to a callee
  that does either. A cursor advancing writes a number; an element written in
  place is a write through a pointer, not to it; neither is storage. A `_`
  target is no place (`assignIsAnon`): it takes its value to drop it and names
  nothing, so it writes nothing and has no type to ask (`siWriteHits`,
  `siTypeWriteHits`), and its value, still made, is read as any other. A
  type that owns its block through a member (a `Set`'s `Dict`, a `String`'s
  `List`) has no pointer field of its own and writes through the member's method
  all the same, which is why the test is not "has a pointer field";
- one lends: returns a type that carries a borrow (`itypeCarriesBorrow`), or may store a
  borrow of `*self` through another parameter (`siStoresOut`: that parameter is a writable way
  to a place that can hold a borrow into what the type owns, `itypeMayHoldBorrowOwned`,
  asked by the types whatever lifetimes the signature names). A store is a handing out as a
  result is, so a type whose only lending is `fn put(self &, out &mut Option[&i32])` changes
  shape as one that returns the view does.

A body that reaches the type only through a field also changes it (row 1035). A call in a
type's own code whose argument is `&mut <place>`, the place being a field of a value of the
type (at any depth: `s.items`, `b.shelf.items`) whose type holds storage (`siTypeHoldsStorage`),
lent to a callee parameter that is writable (`siParmWritable`), counts as reshaping the type
when `siAsk(callee, k, SiModeField)` says the callee reshapes what it is handed (not visible
is yes, pending is pending). `siFieldLentWritable` and `siIsFieldOfCont` do this, called from
`siCallType` before the opaque/global block: the type walk saw no argument reaching the type in
`push(&mut s.items)`, so `s.items.push` while a view into `s` is held was accepted. A function's
own local of the type is skipped (`reshapeUniqueLocalOf`); in the out mode only where
`siRooted` or `siFromGlobal`.

The methods are not the only code that lends from a type or changes it: a
**free function of the type's own module** that takes it by reference counts
too (`siEachFree`, `siFreeFn`). It is a lender when its result carries a
borrow or it may store one of what it was handed of the type (`siStoresOut`), and a writer when it takes the type `&mut`, is visible, and writes
storage through that parameter (`siParamWrites`, the same engine as for a method's
`self`). The two may come from either side, so `Block` with a lending method and a
free `grow(b &mut Block)`, `Cell` with a free lender and a free writer, and
`Heap` with a free lender and a method writer all change shape. The search is
bound to the module the type is declared in (a function there naming it as the
target of a parameter's reference), for this reason: another module reaches the
type only through its public methods, which are read here, and its public fields,
whose writes through another name are the store gap ("What it does not follow").
A package is one module, so this is the type's own package, and its include file
records the verdict for importers as above. Not read: a generic function (its
body is only checked when instantiated) and any free function of a generic type
(an instance is made where it is used, in another module); an `extern` free function
taking the type `&mut` is not counted as a writer (a method that hands storage
to one is). `siDemandMethods` asks for the module's candidates to be checked as it
asks for the methods.

What counts as writing storage includes ending an element: a `mem.finalize` of an element
that needs one, and a `mem.readRaw` that moves such an element out and does not put it back
(`siElementCall`, `siElementMode`). Both the field mode, which a call's check asks, and the
storage mode, which decides whether a type changes shape at all, count them (row 353). Before,
only the field mode did, so a type whose one reshaping function was `clear`, `truncate`, `remove`
or `pop` of a list of Strings was never marked, no borrow into it was held to the check, and
`r.items.clear()` while a view into an element's bytes was held read freed memory.

A callee the compiler cannot read counts as writing (`siVisible`): an
`extern` function, a call through a trait or a function pointer, a function
whose body its package's include file left out, an intrinsic given a writable
place that holds storage. The include file therefore **records** the verdict:
`incRecordShape` appends `ShapeChanging` to the `is` list of each non-generic
type of the package that the package's own compile found shape-changing, and
an importer takes a non-generic type from an include file as it says
(`siIsRecorded`), found or not. A generic type's methods travel in the file, so
its instances are read where they are used. `ShapeChanging` written in the
source only asserts: `shapeDeclaredCheck` refuses (`ErrorShapeMark`) a declaring
type that the methods do not show to be so, wherever their bodies are visible.
The same file records `ShapeKeeping` (`shapeKeepRecordable`) on each non-generic
type of the package that has a method a trait could dispatch to and all of whose
such methods the package's compile found to reshape nothing a caller borrows
(`skMethod`, below); an importer takes the type from the include file as it
says (`skAsk`), and `structCheck` lets a generated include file declare the marker.
The drop the compiler gives a type that owns a `String` or a list (`typeDropName`: no trait's method,
its body unchecked when the file is written) is not asked there: asked, it answered "not read", and a
text format owning a `String` was never recorded (row 354, lane 489; tests
`meta_serialize_shapekeeping_include`, `_include_reject`).
A type the file records both `ShapeChanging` and `ShapeKeeping` is still refused (`ErrorNotShapeKeeping`, from `skAsk`) behind `+ ShapeKeeping` of a trait with a method lending from `self`, as the package's own compile refuses it: the file's `ShapeKeeping` was found without that trait's lends, and `ShapeChanging` says the type writes storage it owns and lends a borrow of it (tests `meta_shapekeeping_lends_include`, `_include_reject`, `meta_shapekeeping_lends_store_include_reject`).

The answer is read from typed bodies, and type check is demand-driven, so a
body the question needs may not be checked yet, or may be suspended further up
the stack (a method whose check reached a function whose walk asks about its
type). `siParamWrites` answers yes, no or not yet: a body is ready once
`DclBodyTyped` says its check succeeded (the flag is set before its flow pass,
so a method asking about its own type reads itself), and a function being asked
about, reached again by a recursion, answers no, an answer that leaned on that
guess being kept only when nothing above it was guessed. Before a gated
function is walked, `shapeWalkReady` finds the receivers of its calls that return a
borrow, whose types declare nothing, and settles each (`siSettle`): it asks for
the type's methods to be checked, which is a demand and so outside any walk, and
caches the answer on `StructNode.shapeinf`. If an answer is not yet known the
walk is queued (`shapeWalkDefer`) and made at the end of type check
(`shapeWalkDeferred`, in `doAnalysis`); a walk that cannot wait (a function
with an `await`, a module's `init`) takes an unsettled type as shape-changing.
A walk made later is the same walk, so nothing else about the function depends
on when it ran. It asks about the globals it would have asked about where it was
put off (`reshapeGlobalLimit`, the count kept in the queue), not every global of
the build: a library's body is not asked about the globals of a module that
imports it, however late it is walked
(`collection_reshape_report_library_success`).

**A library's own globals are stated in its include file (`@reshapes`, row 1196, Bug 145).** The importer
does not ask a library about its importer's globals, and it cannot see the library's own: a program holding
a borrow into a collection through its own handle of the shared owner a library's private `var` global also
reaches (`Rc[mut, Holder]` in `reg`) would call `lib.poke()`, which replaces the list through `reg`, and use
the freed memory, though the same two functions in one module are refused at the call. Under the lifetime
invariant (`doc/design/references-and-regions.md`, "Lifetimes: one invariant, checked from both sides of a
call") the library is the guarantee side, and its interface must state every way its body can end a borrow
the caller holds; a reshape through its own global is one. So the library's compile states it, in its
include file, in the channel `@heldwrites` uses, by the question the body asks where it is visible.
`shapeReshapeRecord` (`shapeinfer.c`) gives each function the types of its universe (every type reachable
from every noted global of the compile) that `shapeTypeReshapes` finds it reshaping, and unions the keys of
every include-file function it runs, found by a walk of the body in the collecting mode of the held walk
(`SiHeldWalk.collect`): a library with no global of its own (`r` calling `q.poke`) carries what it calls,
and a function reaching `poke` through another carries `poke`'s keys. The key is the type as `itypeSpellCat`
spells it, e.g. `@reshapes "Option" "Rc[mut, Holder]" "List"`: a reference or an array is written in full,
any other type by its name alone, so the arguments of a generic struct or enum are elided and a
`List[String]` and a `List[i64]` share the key `List` (the record may refuse more than the body would,
never less: an importer's borrow into an unrelated `List[String]` is refused across a call that reshapes
only a `List[i64]` global). The importer's call-site check
(`siHeldBodiless`, `siRecordHits`) reads it as it reads a visible body's reshape, so the refusal is the same
1339 with the same message ("'poke' changes the shape of a 'List' through a global"). There is no fallback for
a body-less call whose include file records nothing, and the path for a callee handed a borrow of the
importer's own global (`reshapeCallWritesGlobal*`) is unchanged. The record is part of the include file's
version stamp (3). A recorded key is the importer's knowledge of a global it cannot see, so a type some
include file records (`shapeRecordKeyAdd`, filled as the parser reads each `@reshapes`; `shapeRecordKeyKnown`)
counts as reached by a global: without this the questions "does a global reach it" that gate a visible
callee's body (`q.pokeThen[i64]`, whose body is in the file and calls the bodiless `poke`; the importer's own
function calling `q.poke()`) answered no in a compile with no globals of its own, and the record was never
reached. **The recorded key reaches only the callees that may run the recorded function (row 1243).** Row 1196
first counted it for the whole importer compile, so one include file recording `"String"` refused every
function of the program that reshapes a String of its own while a borrow was held (pegasus3d's guidebrowser,
13 times, by another package's `setName`). A recorded key says that some include-file function reshapes such
a value through its own global; it reaches no further than the calls that run that function. So
`reshapeGlobalsReach(cont)` answers for the globals of this compile alone, and `reshapeGlobalsReachFor(fn,
cont)` (`shapeinfer.c`), asked wherever a callee `fn` is judged, answers yes for a real global, else yes only
if the key is recorded and `siRunsRecordKey(fn, cont)`: a callee reaches a library's global only if it runs,
through visible bodies, an include-file function whose record holds the key of `cont`, found by the collecting
held walk and memoised per function. A call the walk cannot read (a virtual call not dispatched by tag, a
function value or closure, a function with no body that is not in an include file, a hand-written `extern`
handed a callable, a virtual death) may run any function, so it counts as possibly running one: the answer is
yes. A body not yet read leaves the question unsettled instead: no, so that no callee is asked on a guess and no
answer kept (`siGlobalsReach` sets the context's `pending`; `reshapeGlobalsReachFor` counts `shapeUnsettled`, and
the walk is made again). Guessing yes there made guidebrowser's correct calls refuse, because the callee's own
answer, taken from what it cannot tell of where its values come from, was kept for good; and a body with an
error is never typed, so what runs it stays unsettled. A type named as a call runs the
`init` its construction selects, so each declared `init` is read as a named call; a type with none runs
nothing. Nothing row 1196 refused is accepted unless the callee's visible bodies end in no recorded function
and no call that is not read (its 15 probes and p11 stay refused 1339). Tests: `collection_reshape_global_link`,
`collection_flow_reshape_global_xpkg`, `collection_reshape_global_xpkg_mutant`, and for the scope
`collection_reshape_global_scope_success`, `_reject` (the callee runs `setName`) and `_mutant` (the callee calls
a function value). **`+ ShapeKeeping` asks the same keys (row 1432).** `skMethod` and `skDeathAsk` (`shapeinfer.c`) list the types a
method's parameters and this compile's globals reach and ask the method of each; a library's private global is in
neither list. After that loop they ask `skRecordedKey`: does the method run, through visible bodies, an
include-file function recording any `@reshapes` key (the memo `siRunsMemoOf` keeps for row 1243)? If so it is
refused 1500 ("runs a function of a package whose include file records that it reshapes `List` storage through a
global"), as when the library's source is compiled. The check names the recorded key, not a type node, so it
refuses a method that runs any recorded function, however the type is reached. Tests:
`collection_flow_shapekeeping_global_xpkg` (include file) and `_src` (source), the same values refused in the same
places. A call through one of core's `MemRegion` hooks (`allocFn`, `resizeFn`, `releaseFn`,
`sizeFn`, which `MemRegion`'s own methods call through a local) is read as running nothing recorded, in this
query only; user code installs the hooks (arenas, actors, tests), so `shapeHookRecordCheck` refuses
(`ErrorRegionHook`, 1427) a function that runs an include-file function with a record stored into one, by a
`MemRegion(...)` literal or an assignment (`collection_reshape_global_hook_reject`); a hook run through code not
read is not refused. A hook installed from a function value (a variable, such as the saved hooks audiomixer's
`noalloc` test restores, or a closure) is not read either, and is not refused: it is treated like an opaque call
inside a hook (an allocator ends in extern code, so refusing a variable would buy no soundness and only force
wrappers). The guarantee stops at function values; row 1125's `&fn` plus ShapeKeeping marker is what would close it.

**An enum** changes shape when one of its variants holds more than the fields the
variants share (`siSumHasPayload`), whatever its methods say (those declared on it are
copied into its variants): a reference narrowed into a variant, or a borrow a free
function returns out of the enum, is a borrow into it, and storing another variant over
it rereads the same bytes as other types. An enum of bare names holds nothing to borrow.

What is not covered: a type that reshapes only through a generic free function or a
free function of a generic type, and (above) a free function of another module
writing a public field.

**A shape-changing element of an array.** `ls[i][j]`, `ls` an array of `List`s, calls the list's
`&[]` with the receiver `ls[i]`, which `fnCallArrIndex` makes an index with `FlagBorrow`
over the borrow of the array that it injects, `(&mut ls)[i]` (a chain of them over one borrow
for `g[i][j][k]` of a multi-dimensional array). That receiver is lent from the array's own place
with a `PlaceStepElem` per index, as a field is (`pwIsElemBorrow`, `pwElemBorrowPlace`, used by
`pwLendRef` and by `pwValue` for the same index written as a borrow, `&mut ls[i]`), and not as a
loan of the array whole with no place to follow: the list is then the container of a borrow into a
shape-changing value (`pwShapeLent`), and the rest of this section applies to it as to a
local's, a field's or a `&uni` reference's. The steps do not tell the elements apart, so a call
or a store that reshapes any `ls[k]` is asked of the loan. An index holding a seam, a range
(`&mut ls[a..<b]`, a slice) and a GPU target's run-time choice of references keep the loan of
the array whole.

### A change through another name

Part (b) of the rule (`reshape.c`, `flowpath.c`'s `pwShapeBorrow`/`pwShapeCall`,
`flowloan.c`'s shape section). When `pwCall` freezes a shape-changing receiver's
path (above) and the place is reached through a reference that others may
write by (`Place.shwrite`: a `mut`, `ro` or lock-permission reference, an `Rc[mut]`
owner, and `mut1` as `mut`; not `imm`, `opaq` or `uni` -- but a `uni` one read from such a way
counts, `Place.uniway` under "The loan walk"), the borrow's loan is *marked*
(`loanShapeMark`, `Loan.shapecont`) — unless the reference is read-only and what it
was borrowed from is a place this function holds a loan on that excludes writers,
where there is no other name. A place reached as `uni` has no other name until a
`mut` borrow of it meets one (`loanAliasMet`, "The loan walk"): its loans are marked
then (`loanShapeLazy`, `loanShapePromote`). Every later call is asked, for each marked
loan's container type, whether it could reshape a value of that type (`reshapeCall`;
answered once per type per call, and once per loan for a loan that points only into
locals, which only a call that reaches one of them is asked of, or one the walk notes
something of):

**What the walk knows of one borrow at one call** (`CallNotes`, `reshape.h`; filled in
`pwShapeCall`), beyond what the types say. The first 16 arguments are looked at.

- **A sibling place** (`ArgApart`, `loanShapeDisjointAt`; below).
- **An argument that cannot reach it** (`ArgUnreached`). The borrow points only into
  locals and the function value called reaches none of them: an argument carrying no loan
  of one of them is not asked (`scanFolder(mods, sub, ..)`, the view held being into a
  local `listing` that only `sub` borrows). A raw pointer argument is always asked.
- **A local held, not written** (`ArgHeldAlone`). The receiver is a reference no other
  name reaches that holds only borrows of locals, none the borrow points into: the
  temporary `text <- a, b` borrows `text` through. It is asked as `&mut text` is.
- **The borrow is the caller's** (`CallNotes.calleronly`, `loanShapeCallerOnly`: through
  references a caller lent and no owner). It points into no storage this function owns, so
  a unique local lent whole counts only for what it reaches that is not its own
  (`reshapeBeyondOwn`): through a borrow, a shared owner, a virtual reference, or a raw
  pointer outside a collection's block. Its fields, elements and variants, what it owns
  through a region that declares `Move` (`Uni`), and a collection's own block (what a raw
  pointer field of a type that changes shape points at, the pointer to core's `MemRegion`
  aside) do not count. So `var it = re.matches(hay); it.next()`, with `re: &Regex`, is
  accepted, the iterator's own matcher holding strings of its own.

**Known limit, under `trust`.** That a collection's raw pointer leads only into its own
block is not checked, as no raw pointer is: it is for the type's trusted code to promise.
A type that changes shape and holds a `*T` into storage someone else owns (a cursor made
`Cur(ui as *Ui, ..)`), lent whole while a view of what the caller lent is held, is taken
to reach only its own, so a method that writes through the pointer is not refused and the
view is left dangling.

- **The receiver**, when the call is a method whose `self` is that type, writable,
  and its place is reached through a shared path (`recvunique` is false: a local,
  or a place reached through `uni` references only, has no other name, but for a
  loan that points into that local, which the receiver then reaches: it is the
  loan's other name. Nor is a receiver `*u` where
  the view was taken through a borrow of `u` itself (`&(**r)[0]` for `r = &u`,
  `loanShapeWayBorrows`), since `r` reaches what the view is into beside the name
  `u`): layer 2
  reads the method's body (`shapeParamReshapes`, `SiModeField` of `siAsk`), which
  reshapes when it, or anything it calls, (a) writes any field of what `self` points at
  (the same engine as the inference of a shape-changing type, asked for any field
  and not only a place that holds storage), (b) calls `mem.finalize` on a pointer
  read from it, of an element type that needs a finalizer (`itypeNeedsFinal`), or
  (c) calls `mem.readRaw` on one, of such a type, and does not write the value back
  into the storage (`siElementCall`; a value read into a local that is only handed to
  `mem.writeRaw` is put back, as `swap` does; `mem.moveRaw` is a move within the
  storage). `clear`, `pop` and `truncate` write the length; `set` on a `List[String]`
  finalizes the String it replaces, on a `List[i64]` runs nothing; `swap`, `sortBy`
  and `viewMut` write no field, destroy no element and move none out, and the bytes
  an element owns stay put, so a view of them is good after a swap or a sort. An
  element replaced by an assignment through another name (`m[0] = s`, which finalizes
  the old value) is no call: it is asked as a store, below. A read-only reference handed to code
  that cannot be read cannot free what it points at (`siReadOnlyRef`). A method whose body is not
  visible (`siVisible`: another package's non-generic, non-inline function, a trait
  call, `extern`) is assumed to (layer 1). A read-only `self` never reshapes.
- **The other arguments**: one that can reach the type (`reshapeReach`: by
  containment, field, element, variant, pointer, reference, owner; a virtual
  reference counts as reaching) by a path the callee's parameter may write (a
  read-only `&` is followed only to the writable borrows and shared `mut` owners it
  holds, `&imm` only to what is past one of those: a `&mut` held inside what was handed
  over, and an `Rc[mut, T]`, can be copied out and written through however they were
  reached, which `reshapeReach` marks `ReachSharedOwner`) — except a local this
  function owns whole, lent or handed over, which can reach it only through a reference or a shared
  `mut` owner it holds. A call with no writable reference, raw pointer, virtual
  reference or borrow-carrying value among its arguments is asked only of globals,
  unless an argument reaches the type past a writable borrow it holds or a shared `mut`
  owner. An argument that
  can reach the type makes the call one that reshapes when its body is not visible, or when the
  callee reshapes a value of the type that is not its own local
  (`shapeTypeReshapes`, `SiModeType`: a whole value replaced, a header field of one
  written, or a call that reshapes one, asked in turn; a `_` target replaces nothing,
  and the call whose value it drops is asked as any call is).
- **A mutable virtual call** (a receiver that is a `&<mut Trait`, which a `&<mut fn` called is:
  `FlagVDisp`, the virtual reference its first argument) hides the type behind it. The trait
  method's declared `self: &mut Trait` names no fields, so `reshapeCall` walks the virtual
  reference the call was made through instead (`reshapeReachOwnerMode`), and that reaches any
  container (`ReachVirtual`): the call is handed something that may reach it, and its body is not
  visible. A closure that captured the list by `&mut`, or a struct that holds it, is the case; a
  read-only virtual reference is asked only where the view's way passes a shared owner or comes
  out of a call through a trait object (`notes->sharedpath`, set by `loanThroughSharedOwner` or
  by a loan with `loanUnseen` that the receiver itself does not carry): `reshapeCallBody` then
  sets `rcRecvRO` to the unmarked read-only reference (the call's receiver, or one passed in
  as an argument) and `rcWalk` reaches `ReachVirtual | ReachBorrowed` through it as it does
  for a closure (row 1707: `collection_flow_unseen_trait_object`). A call made on the view itself is not asked
  (`collection_flow_unseen_success`). An unmarked read-only reference to an erased closure
  (`rcIsClosureTrait`: a trait with a
  `callsig`) reaches `ReachVirtual | ReachBorrowed` as past a shared `mut` owner (bit 8 of
  `ind`, in `rcWalk`'s read-only early return): the closure may hold an `Rc[mut]` and write
  through it, so a call that runs one is asked of a borrow reached through a shared owner (row
  1066: `Engine.say` calling `self.twin()` while a view of an `Rc[mut, Voice]`'s list is live;
  tests `collection_flow_closure_holds_owner`, `collection_closure_holds_owner_success`). A
  trait's own `&<Trait` is unasked where the view's way passes no shared owner and the loan
  is not an unseen one (`Error.report` must keep compiling: `cause.toText(out)` is made on the
  view itself, which the receiver carries).
  **A closure called directly** (row 1205: `tw()` for a local `Uni[imm, Twin]` or `&<Twin`, whose
  `self` is read-only) has the closure as the call's receiver, and `reshapeCallBody`'s argument loop
  replaced the receiver by its virtual reference only for a `MayWrite` `self`, so the view was never
  asked. It is now also replaced where the closure is unmarked and the loan's own path passes through
  a shared `mut` owner (`CallNotes.sharedpath`, set in `pwShapeCall` from `loanThroughSharedOwner`:
  the loan's place has a `shwrite` step in an owner others hold, or is through a `uni` reference
  others reach). The walk then finds the closure as the rule above does. A view whose path passes
  through no shared owner (the manual's `visit(xs: &List, f: &<fn(x: &T))` iterating a plain list, a
  view of a local) is not asked, since a closure can hold a handle to a shared owner but cannot
  reach a plain local's list. A view the function was lent by a parameter has no path to read here
  (its caller checks the call that lent it), so it stays unasked as before. Tests
  `collection_flow_closure_called_direct` (owned and borrowed closure), `collection_flow_closure_held_imm`
  (bit 8 of `rcWalk`'s closure branch: under an `&imm` view only what is past a shared owner counts,
  `rcFound`, and the closure is that), `collection_closure_called_direct_success`. The same for a
  reference narrowed into an enum's variant (a trait pattern's binding), whose call may store
  over the enum.
  **A read-only erased closure handed as an argument** (`apply(x => { ..c.. }, 1)`, a closure
  value passed for a `&<fn` parameter) is asked by the same rule of a borrow that passes through a
  shared owner, and is not asked of one that points only into locals by no such path
  (`CallNotes.localview`, set beside `sharedpath` in `pwShapeCall`; skipped in `reshapeCallBody`'s
  argument loop): a closure holds no route to a local no shared owner holds, and a `&mut` it holds
  cannot be written through a read-only closure (Error 1397). Found when the closure captured a
  view `c` into a local enum's payload while a `&mut` of the enum was live: the capture made the
  argument "reached" (not `ArgUnreached`), and the 1066 walk then took `apply`'s call of `f` for a
  store over the enum (row 1701, test `enum_flow_closure_arg_local_view_accepted`). A closure called
  directly as the receiver is asked as before.
- **A closure handed beside a borrow** (row 1207: `go(&*rv, &t)`, `visit(&rh.items, &g)`,
  `viaView(rv.style(), &t)`, `Eng(t)` by value) is refused at the call, not in the callee, whose body
  is accepted for a borrow it was lent by a parameter (the callee cannot know the closure holds the
  owner the borrow passes through). `pwClosureArgs` (`flowpath.c`, in `pwCall` after `pwArgsTwice`)
  takes each argument with a near loan through a shared `mut` owner (`loanSharedView`) beside
  another argument whose type `reshapeHandsClosure` (`reshapeReachMode` with the `ReachClosure`
  bit, set where `rcFound` meets an unmarked closure's virtual reference): `loanClosureArgReport`
  names both arguments and the borrow's source. The check is call-local: a later use of the borrow is
  not asked. It runs only if the function is path-walked, and a borrow that is the call's own
  temporary sets no holder gate, so `flowGateLentCall` sets `FlowGateShape` for a call with more
  than one argument, one a reference and another reaching a closure (it runs only for calls that
  already had a borrow-like argument). Concrete closures and generic `F` are caught by the
  instance's own direct call (`g1`/`g2`/`g3`), not by this check. **A closure marked `+ Sendable`
  is not asked** (`rcClosureBit`, `reshape.c`: `ReachClosure` is not set for it). A value made
  `Uni[fn() + Sendable]` or `&<fn() + Sendable` was held where it was made to what Sendable asks of
  each capture (`fnSigMarkRefusal`), and Sendable refuses a borrow, a raw pointer, a traced
  reference, an `Rc` and an owner without a race-safe permission (`Arc[mut]`, `Rc[Rwcell]`): the
  closure holds no shared `mut` owner to store over what the borrow is into (manual,
  conc-sharing.html, "Sendable"; `refThreadBinds`, references.md). What Sendable lets a capture
  hold that writes is `Arc[Mutex, T]` and `Arc[Rwlock, T]`, reached only by taking the lock, which
  a borrow through one holds (it is no 'shared mut owner' path: `loanThroughSharedOwner` is false
  for it), so such a closure blocks and frees nothing. A global `var` a closure names is not a
  capture and is not checked by Sendable; the global rules already ask for it (probe `g1`: refused
  in the callee and at the call). The narrowing is only of this bit: the rows 1066 and 1205 walks
  still see the virtual reference. It is needed by pegasus3d's `actor NetWalk` (its generated
  `run` sender: the actor's handle borrowed beside `Msg.run(g, deliver)`, `deliver:
  Uni[fn(ev) + Sendable]`). Tests `collection_flow_closure_arg_beside_borrow`,
  `collection_flow_closure_arg_temporary`, `collection_closure_arg_success`,
  `collection_closure_arg_sendable_success`.
- **A call through a virtual reference marked `+ ShapeKeeping`** reshapes nothing
  (`shapeKeepingCall`, tested first in `reshapeCall` and in `siCallType`): the value behind the
  reference was held to it where it became one (`shapeKeepsVia`, below), so a borrow into a
  collection survives the call. An unmarked one is the "body is not visible" case above, and its
  message says the mark would keep the borrow.
  **What the value holds and does not show (`skHeld`, `siHeldWalk`).** What is behind a virtual
  reference has captured what no type shows, so the questions below, asked of the types reached,
  cannot find what it writes. A method, or a `final` the value's death runs, is refused outright,
  whatever it reaches, where it or anything it calls does either of these with a virtual reference
  it holds and that is not itself marked `+ ShapeKeeping`: calls on it a method declared to write
  through its `self` (`siHeldWrites`), or lets an owning one die (a store over it, a scope's end, a
  temporary, a `final` of what holds it). A death counts whoever built the reference, but for a
  parameter taken by value that the caller handed in. A value that holds such an owning reference by
  value is refused for its own death too (`skDeathAsk`, `DeathVirtual`). Held (`siHeldExpr`) is anything but a parameter
  the walk was not told is held (a borrow or view of it counts as the parameter), a function named, and a
  value an `init` or a type literal builds where it is used: a field, a global, a local, a call's
  result. Of the value's method every parameter is held (`skHeld`): the call is made through a
  `&<mut Trait + ShapeKeeping`, which says nothing of what the caller passes in, so a method that
  calls a virtual reference it is handed, hands it to a function that does, or lets an owning one
  it is handed die, refuses the value; a parameter marked `+ ShapeKeeping` promises for itself. In a
  function the walk reaches, a parameter is held where the call that reached it passed a held
  value. The walk is its own, not `siAsk`'s: it follows every visible callee (an `init` a
  construction calls included, its arguments the parameters after `self: &new`) and every `final` a
  death runs, whatever they are handed, carrying which parameters were handed held values, and for
  a call dispatched by tag it walks each variant's method (`siHeldVariants`). A callee an
  include file leaves the body out of (`siBodiless`: `extern`, in a file carrying line marks) is
  asked of its record, `@heldwrites`, which the package's own compile wrote from the same walk
  (`shapeHeldRecord`, [module](../nodes/module.md), "The held record"): an imported function, a
  method, a variant's method, and a `final` that a death runs (`siHeldDeath`, `skDeathAsk`). It
  does not ask: a call of a function reference; a call, through a held virtual reference, of a
  method declared `self: &`. Tests:
  `collection_flow_shapekeeping_held`, `collection_shapekeeping_held_success`,
  `collection_flow_shapekeeping_held_params`, `collection_flow_shapekeeping_init`,
  `collection_flow_shapekeeping_held_xpkg`, `collection_shapekeeping_held_link`.
  **What is asked of a method (`skReached`, `skCollect`)** is every type its parameters, what a
  closure captured and the globals reach by a shared mutable path: each shape-changing struct, and
  each owning reference's type (`reshapeOwnerCont`) held at a place reached that way, virtual ones
  included, since storing over that place frees what it owns. Each is a type-mode question
  (`SiModeType`) of the method's body and its callees; for an owner, `reshapeStoreHits` answers yes
  to a store over an owner of the type or over a value holding one by value or through owners. The
  owner of the value whose method is running is such a place (Tests: `collection_flow_shapekeeping_owner`,
  `collection_shapekeeping_owner_success`). An `opaq` owner is not listed: it gives no way to what it
  points at, so no borrow is through it (an actor's handle holds one).
- **A result tied to a virtual receiver (Bug 92, lane 461).** A method called through a virtual
  reference whose result carries the receiver's loan (an elided or named return tied to `self`) is
  lent like any receiver (`pwCall`, `pwShapeLent`), with the trait as the container
  (`rcIsVirtualCont`, a trait that is no enum): the hidden type may change shape, so every later call
  that is handed a value declaring the trait (`rcWalk`) or the reference itself is asked, and a
  visible body cannot be judged against a trait (`ReshapeUnseen`). `+ ShapeKeeping` keeps what the
  caller borrowed *elsewhere*, not the value's own state, so for a trait with such a method
  `skAsk` asks the receiver's own state as shared (`skOwnShared`): a type whose method reshapes its
  own storage is refused where it becomes the marked reference (1500). An owner lent as the receiver
  keeps its own owner-lent walk. Tests: `collection_flow_virtual_return_tie`, `_ok`.
  **Only a store over a place that changes shape counts (row 340, lane 467).** Under `skOwnShared`
  a field of the asked type written (`siTypeWriteHits`, the header branch) is a reshape only if the
  place's type is, or holds by value or through an owning reference, a shape-changing type
  (`siStoredShaping`, exported as `shapeStoredShaping`), or, under `skOwnShared` alone, is or
  holds by value an owning reference, which frees what it points at (`self.u = Uni[i32](9)`):
  `self.buf = String()` and
  `self.texts[i] = s` still refuse, a `usize` cursor or a `bool` flag stored beside the lent list
  does not (the manual: writing a field or an element is free). Appends and other reshaping calls
  count as before. The answers are kept apart in the memo (`SiOwnKey`, a bit of the mode). Tests:
  `collection_flow_skownshared_stores`, `_ok`.
- **A virtual reference held as a field, walked for what a type reaches** (`rcWalk`,
  `reshape.c`): unmarked, it reaches "anything" (`ReachVirtual | ReachBorrowed`: a trait is
  open, so an implementer may hold a shared owner of the very collection a borrow is into), so
  every struct holding one, at any depth, reaches every container, and a call to code the
  compiler cannot read that is handed such a struct is refused. One marked `+ ShapeKeeping`
  reaches nothing more than the struct's other fields do, on the same promise as the call above,
  held where the value becomes the reference (Bug 30; cancelgroups' registry of `Uni[Wakeup +
  Sendable + ShapeKeeping]`). Tests: `collection_flow_traitfield_marked`, `_unmarked`, `_refuse`.
- **Globals**: handed nothing that reaches the type, a visible callee still
  reshapes if it does so by something that is no parameter of its own
  (`SiModeOut`, which skips what is reached from the callee's parameters). What it counts is a
  store into what a global gave (`siFromGlobal`): a place or argument that names a global whose type
  reaches the container's, a local holding a way to such a value (an owner or reference copied from
  a global, a pattern's binding of `match cur`; `siGlobalLocals`, to a fixed point, over
  declarations, assignments, swaps and locals lent writable to a call that has one), or a call that
  brings one: its callee names such a global, itself or through what it calls (`SiModeNames`), or
  cannot be read and answers a value that reaches the type. A value of the type a local holds
  itself is a copy and not followed. Not followed: a global's value written through a `&mut` to a
  local and read back by the local's name. Test: `collection_flow_reshape_global_owner`.
- **A borrow into a `var` global** is asked of every call, whatever the call is handed
  (`ReshapeGlobalView`, from the `globalview` argument of `reshapeCall`): a function may write a
  global by its name, and no summary is kept of which. A loan is a global
  view (`loanShapeGlobalView`) when its place is rooted at a `var` global or a static
  (`loanPlaceInGlobal`: by the name, or through a reference whose own loans were of one, as the
  `[]` of `gl.items[0usize].label.view()` leaves in its stand-in), and `pwShapeLent` marks such a
  loan for the check though its path is not shared (it still freezes against the same name, as any
  unmarked loan of a path does). Every kind of loan is marked, an exclusive `&mut gl[0usize]` too
  (Bug 89: it was left to its own freezing, which stops only the global's name in this function,
  never a callee that writes the global by name; `collection_flow_reshape_global_excl`).
  `reshapeCall` asks the ordinary check first, then, for such a loan,
  answers yes to a call that is not exempt (`reshapeExempt`: an intrinsic, an init, `+ ShapeKeeping`)
  when its code is unknown (a virtual call or a call of a function value, a `&fn` held in a field,
  parameter, global or local; an `extern` C function handed anything whose type can reach something
  callable (a `&fn`, a virtual reference, a closure or trait object an owner holds: `FnSigTag` or
  `VirtRefTag`, by fields, pointers, references, arrays, tuples and aliases),
  `shapeExternHandsCallable`, which C may call back; or a Cone function whose body is not visible; any
  other `extern` names no Cone global and stays asked of what it is handed), or when the shape
  inference finds it reshapes a value of the container's type through a global, with a virtual call,
  a function value or such an extern called anywhere in its body, or in what it calls, taken to write
  any global (`shapeTypeWritesGlobal`: `SiModeOutG`/`SiModeTypeG`, the global-only and type modes
  with `SiCtx.opaque`). So the allocator's call of a region's `&fn` (`MemRegion.allocFn`, core.cone)
  makes `String.from(view)` one that is refused, which nothing names. The inference already counts a
  callee's write through a global (`SiModeOut`); only the opaque call is new, and nothing else asks
  the new modes. Not followed: a global of a C-named module (`mod @c`) is an external symbol, which C
  can write from an `extern` function handed nothing; any other global's symbol is internal
  (`genlLinkage`).
  The call that lends the borrow from the place the loan was reached through (`view` in that chain:
  the loan is held by its receiver's root) is not asked, unless it may itself store over the type
  through a global (`reshapeCallWritesGlobal`): a method called on an element or a variant's
  payload of a global, which stores that global, is asked as any call is. A `let` global is no
  global view: nothing writes it.
  A borrow reached through a reference a caller lent (a `&mut Ed` parameter that may have been
  called with `&mut gl`: the loan is `rootsext`) is the same, where some `var` global reaches the
  container's type (`reshapeMutGlobalsReach`; `loanShapeGlobalView` answers 2, `ReshapeGlobalMaybe`):
  the callee cannot tell the reference from the global. `flowGateShapeAsk` sets `shapeglobal` for such
  a lend too, so the function is walked. A program with no `var` global of that type is unaffected;
  a global whose type is not yet worked out is taken to reach it. A call result's loan whose
  borrows point at values of traits alone (`&<Error`) is no global view where no global could
  hold such a value (`pwNoGlobalHolds`, `loanNoGlobalHolds`): a global's type is walked through
  every field, variant, element, reference and raw pointer, and a virtual reference or an unknown
  type in it could be anything. So core's `Error.report`, walking `self.source()` for an error
  that holds a `String`, is not refused beside a `var` global of `String`s. Tests:
  `collection_reshape_report_global_success`, `collection_flow_reshape_report_global`.
- **A call handed a borrow of another module's global** (`flowGateGlobalHanded`, `pwGlobalHanded`,
  `FlowGateShape`): the callee's body was checked against its signature, with no knowledge that
  the reference it holds may be a `var` global of the caller's module, so a view it holds across a
  call that stores over that global by name was never asked. The call is asked
  `reshapeCallWritesGlobalByName`, which answers by the inference mode `SiModeOutN`
  (`shapeTypeWritesGlobalByName`): the counting of `SiModeOut` (a store counts where what is
  stored into came from a global, not through the callee's own parameter alone) with the
  opaque-call rule of `SiModeOutG` (a virtual call, a function value or an `extern` handed a
  callable counts as writing any global; `SiCtx.opaquecalls`). `SiModeOutG` is not used for it
  because its opaque mode also counts every store through a parameter and every death of what
  the callee was handed, which the callee's own body is checked for against its signature. A
  callee with no visible body (`!siVisible`, an include file's function) is asked as unknown
  code. The call is asked only when it is also handed something callable
  (`flowGateCallableType`: a function value, a closure, a virtual reference, down references only):
  without that, a call handed the borrow alone (`gl.items.push(x)`, `gl.items[0usize]`) reaches
  unseen code only through the allocator's region function or the panic hook, which hold no view
  across it, and asking would refuse ordinary code (the first build did). Known limit (row 1160's
  per-argument summaries close it): unseen code the callee reaches through function references it
  holds itself, and a callback kept in a struct field, is not asked. Tests:
  `collection_flow_global_handed_reject`, `collection_flow_global_handed_generic_reject`,
  `collection_global_handed_success`, `collection_global_handed_generic_success`,
  `collection_global_handed_nocallable` (the limit: accepted).
- The same name changing the collection (`loanShapeSamePlace`) is the loan's own
  freezing, which reports it; the shape check skips it where the loan freezes
  (`loanShapeFrozen`).
- **A store** is asked of each marked loan the same way (`pwShapeStore`, from `pwStore`
  and `pwSwap`, for a place that is no local named whole, and none this function owns
  whole: `reshapeUniqueLocal`, but for a loan that points into that local; a local
  named whole is asked for those; `ReshapeStore`, `ErrorShapeStore`). A loan that points
  only into locals is skipped unless the store reaches one of them: the place's root
  variable; through a reference others may share, what that variable holds instead;
  and through a reference itself read through a borrowed one (`**m`, `Place.far`)
  both what it holds and, where the last reference is `uni`, the root, and so too
  through a `uni` reference read from where others may write (`**o` of an
  `Rc[mut, &uni T]`, `Place.uniway`). A `uni` reference's referent is its own only
  while nothing else reaches the reference. It reshapes
  (`reshapeStoreHits`) when the value stored over is the loan's container itself, or
  a value that holds one by value (`ReachContained`) or through owning references
  alone (`ReachOwned`: `Uni`, `Rc`, `Arc` or a region a program declares, with fields and
  elements, but no borrow or raw pointer, between: a replaced owner is freed, or
  loses a count, and the last owner's going frees the collection; so a store over the
  owning reference, a field holding it, or a struct holding it is refused), or, for a collection, an element
  that needs a finalizer found by indexing the container (`reshapeElementOf`: a chain
  of field steps and dereferences ending in a call of a method whose receiver is the
  container, as `m[0]` is). `m[0] = s` on a `List[String]` replaces and finalizes a
  String, so a view of the old one's bytes dangles; `m[0] = p` on numbers, a field of
  a struct that merely holds a String, and a field of the element written through the
  borrow of the element do not. The place the store names is skipped as a call's
  receiver is, where the loan freezes it or where it is another field of the same
  root, except past a copyable owner (`Place.owned`: two `Rc[mut, ..]` fields may own one
  collection, `loanShapeDisjoint`, bug 88). An argument that is a borrow (`&mut hist`) of
  such a sibling place (`loanShapeDisjointAt`, the loan whose site is the borrow, 1339 Option A) is a
  value the function owns whole to `reshapeCallBody` (`ArgApart`): it counts only for
  what it reaches through references, pointers and virtual references, and the per-type answer cache
  is skipped for the call. A method's receiver is not asked this way. A function that does so on its own account, handed a reference, is a callee
  that reshapes (`siTypeWriteHits`, which asks the same). The gate
  (`flowGateShapeStore`) sets `FlowGateShape` for a store into a struct-typed place that is no
  local named whole, in a function that has lent.
- **A release** runs code no call node names: a `final` where a value dies, and a region's `alloc`,
  `init` and `aliasRef` where a reference is made or copied. Each is asked what a written call of it
  would be. `shapeEachDeath` (`shapeinfer.c`) names what a death of a type runs, walking what
  generation walks (`genlFinalizeAt`, `genlRegionDealias`, `genlGenDrop`): the struct's `final` and
  its enum's, each variant, field, tuple and array element, a lock guard's release, an owner's
  `dealiasRef` and `free` and the death of what it owns, and, as code the type does not show
  (`DeathVirtual`, `DeathFrame`), an owning virtual reference not marked `+ ShapeKeeping` and a
  generator's frame. A collection's elements die in its own `final`, whose `mem.finalize` is itself
  a death. `reshapeDeath` and `reshapeHook` (`reshape.c`) ask each. Both sides ask:
  - the borrowing function's walk (`pwShapeReleased`): at a scope's end (`pwScopeEnd`, each variable
    still holding its value), a store over a value and a `_` target (`pwStore`), a statement's
    temporaries and the fields a destructure leaves (`pwTempDies`), `mem.finalize`, an allocation and
    a counted copy. The refusal is pended, so a release after the borrow's last use is accepted. A
    loan that points only into locals is asked only by a death that carries a loan of one. A
    `return` releases after what it hands back is on its way to the caller, so its temporaries,
    locals and by-value parameters are asked first of the borrows the result carries and those
    stored through a parameter (`pwReturnReleases`). At a scope's end and a `return`, a local or
    parameter the walk does not track and flow lists no release of (`VarLendReleased`) was handed
    on at every exit and is not asked (`pwDiesAtExit`); a store over one is still asked.
    **The deaths of one value come in order** (row 1162): its own `final`, then each field that finalizes as
    declared, then each owning reference it holds directly (the order generation emits them). `pwDeathOrderFn` marks each death a reshaper or a reader
    (`shapeParamReshapes` on its `final`; `itypeDropReadsBorrow` on the dying subtree, `DeathVirtual`
    always a reader), and `reshapeDeathOne` asks one death alone. A reader that dies after a
    reshaper, while a loan the reshaper's death would invalidate is still held, is refused (1339):
    the reshaper has freed what the reader's `final` then reads. The walk also runs for the
    containers `pwUnseenTypeConts` gives (a value seen only through a virtual reference), not only
    for those the walk tracks. **Own storage:** a loan a method handed out of a variable's own
    storage (`loanOwnPlace`: a loan with `by` set, not a borrow of the whole variable) is held by
    another part of the same value; at the variable's death `pwSelfBorrowDeath` runs the same
    ordered walk with that loan (`loanSelfDeath`), reshape being `shapeParamReshapes(final, 0)`
    (any reshaping of self), so `b.p.r = &b.g.names[0]` is refused when `g` dies before `p` and
    accepted with the fields swapped. A by-value parameter is such a variable, but is not on the
    scope stack: `pwParmSelfDeaths` runs the same at every `return`, the implicit one included.
    A borrow through a `Uni` a field holds (`&*b.w.u`: `ownertype` set, `owned` not) is an own-place
    loan as well. The model follows generation: the fields that finalize come first, then each owning
    reference a struct holds directly (`genlStructDrop`, `siDeathStruct`), so a borrow through a
    direct owner field is never freed before a later field's `final`, and one through an owner held
    inside a struct or tuple field is, with that field;
  - the callee's record, in the type modes (`siDeathNode`, and a parameter taken by value, at the
    body's end). A local or parameter that flow lists no release of (handed on at every exit:
    `Option.take`'s `out`) releases nothing (`VarLendReleased`, read once `releasesknown` says the
    lists are final; until then every one counts). What a release runs is demanded with what a
    function calls (`shapeDeathFns` in `fnBodyDemandReach` and `shapeDemandCallees`).
  What is asked of a death's `final` (`reshapeDeathChanges`) is what `reshapeCallBody` asks of a
  call handed a value the function owns whole: where the dying value reaches the container beyond its
  own storage (`reshapeBeyondOwn`: its fields, elements, what it owns uniquely and a collection's
  own block are its own), whether the `final` reshapes one (`shapeTypeReshapes`), an unreadable
  one, or a trait as the container, being taken to; else whether it does so through a global. Code
  the type does not show is asked as a mutable virtual call is: refused where the reference reaches
  the container. So a `List`'s own death reshapes nothing by itself, and its elements' `final`s
  count. In the callee's record a death counts as a local lent whole does (`siCallType`): only past
  a shared `mut` owner or a writable borrow. The loan the dying value itself carries goes with it:
  the refusal is pended on what else holds it (a `drain` putting its list back is accepted).
  A borrow into a global (the global modes) is asked besides: code the type does not show, an
  unreadable function, an `extern` one handed anything callable, or one that writes the global's
  type (`shapeTypeWritesGlobal`). A collection gives its block back through a region's `&fn`, so its
  death is such code. A region's hooks are asked of global borrows only. `shapeKeepsVia` holds the
  `final`s a value's death runs to what its methods are held to.
  An arena's death (a `NoLoanMut` struct) runs the `final` of every value it holds, and those enter
  through raw memory (`alloc[T]` links `typeRecord[T]().finalize`), so no field shows their type.
  The compiler records them: `shapeArenaNote`, called at the end of a method's signature check
  (`fnDclTypeCheck`), keeps the type of each by-value parameter after `self` of a method of a
  `NoLoanMut` struct (`alloc[T]`, `new a[T]`, `DynArena.alloc`), for the whole program and not per
  arena, unfiltered (a type with no `final` yields no death). `siDeathStruct` walks the records
  after a `NoLoanMut` struct's fields, so every consumer of `shapeEachDeath` asks them as it asks a
  field's: the reach and `shapeTypeReshapes` question, the callee's death record, the ordered walk
  and the loans released at a scope's end, and the `final`s demanded. It over-approximates (an
  arena that never held a `T` is asked of it), so it can only refuse more. The record is complete
  once the bodies generic instances left have been made: `settleBodies` closes it
  (`shapeArenaClose`) after its first `fnBodyDrain`. Until then a `NoLoanMut` struct's death is
  `DeathUnsettled`, which each consumer takes as not yet answerable (`++shapeUnsettled`, a pending
  answer, `ShapeKeepsPending`) and the walk is made again after the close. A type recorded after the
  close (a body a deferred walk makes) is counted in `shapeArenaLate` and is not waited for. A
  `T` that a separately compiled package allocates into an arena reaches the program's record through
  its include file (row 1166): `incSeedArena` (`ir/incfile.c`) writes `@arenaheld` after `struct`/`enum`
  on each type the package declares that it allocates and whose death runs code. A type allocated as
  `Rc[mut, T]`, an instance, an array or a tuple is walked with `shapeEachReached` (the death walk with
  a visit hook on each struct; `incMarkReached`), and each declared, non-generic, non-instance,
  non-trait, non-variant struct reached whose death runs code is marked, a private one declared into the
  file (`incWant`). The importer's parse of the marker calls `shapeArenaImport` (`parser/parsetype.c`),
  which records the type as `shapeArenaNote` does. A type of another package is marked by that
  package's own file, which the program loads through the kept `import`. The marker is accepted only
  where a module block is (`ParseState.generated`); written in source it is `ErrorHeldRecord`.
  A call is where an arena may die as well (row 1171): `reshapeCallBody` takes an argument handed by
  value (not a reference or pointer) whose death walk goes through a `NoLoanMut` struct (a pool, a
  struct holding one, the arena itself, a method's `self`; `shapeOwnsArena`) and asks it as a death
  (`reshapeArgArenaDeath`: `shapeEachDeath` with `reshapeDeathAsk`, as a local's drop is asked). When
  the walk reaches the container, the argument counts as capable and writable, so the question the
  call always had decides: the callee's summary says whether the parameter dies in the callee (a
  callee that returns it keeps the arena alive and is accepted), and a callee the program cannot
  read (`extern`, an include file's function) is refused. It over-approximates there: such a callee
  is refused when a recorded `final` reaches the container even if it hands the arena back. The
  message is the call's own (`'f' is handed something that reaches a 'List'`). Before this the
  prefilter dismissed the call, because the arena's recorded types are on no field of the pool.
  Open: an arena that holds a loan stored into it by a call (`pwCallStores`, Bug 76) is a different
  mechanism and is not covered (row 1203).
  Not asked: `:=`, which releases nothing where it stands.

**A reference variable lent writably is a second name** for what the reference borrows. A view through
a reference that is frozen rather than marked -- into `*r` of a `&uni`, or of a `&mut` nothing else
writes by yet, or into `**m` -- is frozen under the one name it was taken by, which `&mut r` does not
touch (a place and its dereference are apart). The two meet at whichever comes second.
The view first: `loanShapeRefView` notes the container on the loan (`refcont`), and a borrow that
writes, of a variable's own storage, of a value that may hold a reference, marks every such view held
through that variable (`pwLend`, `loanShapeRefLent`). The borrow first: a view through a `uni`
reference read through a `mut` borrow (`Place.far`, `loanHoldsUniqMutOffLock` on what the root held as the borrow was made, `Loan.way`, not on what it holds now; the borrow of a lock's guard is not counted) is marked as it is made,
its roots the locals along the way (`refway`, `loanRootsNote`), so a store through `r` reaches it.
Such a place is `Place.uniway` too: its roots stay the way's locals, and a view into a collection
under an owner (`***m`, an `&uni Uni[List]`) takes the collection as its container (`pwShapeLent`),
so a push through `r` is refused as a store over the owner is.
Either way the freezing stays, so a change by the view's own name is reported as before; the mark adds
the store and call checks, which refuse only a change made while the view is still to be used. The
views noted are a method's or a function's borrow into a collection (`pwShapeLent`), a borrow into what
an owner owns (`pwOwnerLent`), and a narrowing into a variant, whether followed (`pwNarrowShared`) or
not (`castNarrowedSum`: by a `uni` reference, or a match's own `&`).

**An owner is a shape-changing value too.** Storing over an owning reference (`Uni`, `Rc`, `Arc`, a
program's region) frees what it points at, so a borrow into what an owner owns (`&mut *s`, a field of the
pointee, an owner lent where a borrow of its contents is wanted: a place that dereferences an owner,
`Place.ownertype`) is marked for the same check, with the owner's reference type as its container
(`pwOwnerLent`, called from `pwLend` for every such loan; `reshapeOwnerCont` gives one node per type,
which the inference's memo keys by). The marking is `pwShapeLent`'s without its freezing: marked at once
where the place is reached through a path others write by (`shwrite`), lazily where a `mut` borrow of a
`uni` place makes it an alias loan, so a local owner lent `&mut` beside a borrow of its contents (an
alias event, `loanAliasMet`) is asked and a plain local with one borrow is not. Where the borrow is
also into a collection (`pwShapeLent` marks it after), the collection is the container, and the
owner of the collection is asked by the store rule above (`ReachOwned`). Nothing else differs, the
rules reading the container through `reshapeIsOwner`: a call reshapes it when it is handed a path it
may write to a place holding one (`rcWalk` matches the reference type with `itypeIsSame`) and its body
stores over one (`siTypeWriteHits`, which does not count a field of the pointee, or the pointee
written in place, as a header write); a store does when it replaces one whole or a value holding one
by value or through owners alone (`reshapeStoreHits`). A local holding an owning reference is the
owner's own place (`reshapeUniqueLocalOf`), reached by no other name but a borrow of it: a loan's own
root variables are listed beside the loan even where the owner is shared (`loanRootsNote`), so
`&mut r` lent to the call that replaces `r` is asked. The receiver's own borrow of an owner
(`t.task.run()`: an owner lent as `self`, the loan `recvloan`) is asked as any argument is, since what
the receiver holds may lead back to the owner, which the method then stores over. A virtual call's
receiver (`FlagVDisp`: a method of an owned trait object, an owned closure called) is not asked, so one
that leads back to its owner is accepted [differs]. The other exception
(`reshapeOwnerAbove`, `reshapeCall`'s `skiprecv`) is a unique owner (`Uni`, a region that is `Move`)
whose receiver reaches an owner of that type only through what it owns uniquely: no shared owner,
borrow, pointer or virtual reference it holds leads to one, so every owner it can store over is below
it (a node's method called through its owner, `left.insert(v)`), and only the other arguments are
asked. The borrow is handed to this very call, so a replacement is reported at the call
(`loanShapeNow`). The check does not tell two owners of one type apart.
An owner of a trait object (`Uni[Gadget]`, `Rc[mut, Gadget]`: a `VirtRefTag` with an owning region) is an
owner like any other (`reshapeIsOwner`), the borrow a method of the trait lends an owner's contents. `rcWalk`
reads a virtual reference as it does for a collection: its implementers are unknown, so it reaches any container
(`ReachVirtual`), an owner included. A call through a mutable virtual reference is then asked as a call whose body
cannot be read, and replaces any owner of the type a borrow is held into, the object's own other methods
(`o.bump()` while a borrow `o.count()` lent is held) and the owner lent as `&<mut` beside a `&<` of it included.
`+ ShapeKeeping` on the owner (`Uni[Gadget + ShapeKeeping]`) and on the virtual reference it is lent as is the
cure, as for a collection.

**A reference a call returned** is held by a stand-in wherever it is dereferenced ("A
borrow any other value yields"). `ui.items[0usize].label.view()`: a `List`'s `[]` is a
call, so the place `.label` is read through the reference it returned, and without the
stand-in the `view` would have no loan on the `String` at all (only the `[]` loan on the
`List`, marked for the `List`'s shape, which a call that grows a `String` does not change).
With it the walk goes on as for `let item = ui.items[0usize]; item.label.view()`: the place
is the reference's referent, shared and written by the reference's permission, and its loan
is marked for the `String`. `collection_flow_reshape_through_call` pins the refusals and
`collection_reshape_through_call_success` what stays accepted.

**A side of a swap** reached through a call's result is read through that stand-in, so
the other side gains what is read there and what it gives is stored into every holder the
reference may point into (`pwStoreInto`). As in `t = l[0usize]`, what is read out of the
slot a call lent does not carry the loans that call made itself (`pwReadsOwnSlot`, kept
per side, since the other side's walk may make a call too); without that `l[0usize] <-> t`
left `t` borrowing `l`. A side reached through a raw pointer is no place: it gives the
loans a read of it carries, and nothing is tracked as stored there, as for a plain store.
`lifetime_mix_swap_through_call_refused`, `..._escape` and `..._ok` pin it, and
`lifetime_mix_store_through_call_refused` pins the same of a plain store.

**An element in an `imm` path.** A method's returned borrow is a plain `&Item`, whose permission
alone says another holder may write it (`Place.shwrite` of the reference's type), so a source lent
`&imm` lost its imm-ness at `src.items[0usize]`. `pwElemView` flags the receiver's loan
(`Loan.elemview`) when the method returned an element out of the receiver's own block: a
`&Struct` whose struct the receiver holds only in the block its pointer field points at
(`pwHoldsElements`), the call handed no other borrow the element could come from, the receiver
reached through a reference nothing writes by (`shared` and not `shwrite`), and no `var` global
reaching the element's type (`reshapeMutGlobalsReach`: a method with a body of its own could
return a borrow into one, which is not an `imm` path; this only reads the global-view fact and
changes no global rule). `pwThrough` then reads a reference variable (a stand-in or a name) that
holds only such loans, plus the caller loans of `&imm` parameters, as not written by another
holder (`pwHoldsUnwritten`): `pwShapeLent` freezes the path as it does for `src.one.label.view()`
and does not mark the loan. Any other loan in the holder's near set (a local, a global, a
`&mut` parameter, a method that is not an element holder) keeps the type's answer. Not covered:
`get`'s `Option[&T]`, a `&uni` source, the plain borrow `imm r = &src.one` (name it `&imm`).
`collection_reshape_imm_source_success` pins what is accepted, `collection_flow_reshape_imm_source`
and `collection_flow_reshape_imm_source_global` what stays refused.

**What a call must reach to reshape the viewed value** is asked of the viewed value's owner.
A marked loan records, beside its container (the `String`, the `List`), the struct that holds
the container as a field where the borrow was taken through that field (`loanShapeOwnerSet`,
from `pwViewOwner`): `item.label.view()` is of `Item`'s `label`, and `ui.texts[id].view()`, the
element a `List[String]`'s `[]` returned, is of that list (`pwHoldsElements`: the list's only
`String`s are in the block its pointer field points at, and the call is handed no other borrow
the element could come from). `reshapeCall` then walks each argument's type for the owner
(`reshapeReachOwnerMode`) instead of for any value of the container's type: the owner reached by
a path the callee may write by (by containment, a field, an element, a variant, a pointer, a
reference, a virtual reference), or a reference or pointer that points at a container of that
type, or at an array of them (`rcDirect`), which may point at this very one. A container held as
a field by a struct that is not the owner is another value and is not reached. This is why
`dl.text(ui.items[0usize].label.view())` is accepted for a `Dl` that holds a `String` and no
`Item`, and `ed.grow(...)` for an `Ed` that holds the `List[Item]` is not. No owner is recorded
(and the check asks for any value of the container's type, as before) for a receiver that is no
field and no such element (`s.view()`), for a field that holds a reference or pointer
(`r.s.view()` with `s: &mut String`: the `String` is some other struct's, which the reference may
point at, so the struct with the reference field is not its owner), for a field of a trait or an enum (a type that
implements it holds the same field), for an element a call returned from other borrows, and for
a free function's borrowed argument. The receiver of a call that is the container itself, a
`String` appended to, is asked as before unless it is another value than the viewed one: it is
written as a field the struct holds by value (`pwReceiverFieldOwner`: `ui.input.clipboard`, through
borrows and conversions; not a name, an element a call returned, a field holding a reference, a
variant of an enum), the viewed value is a field held by value or an element of such a list
(`loanShapeOwnerByValue`, from `pwViewOwner`), and the two structs differ (`reshapeCall`'s
`recvowner`): a value is the field of one struct only. Stores (`reshapeStoreHits`) and globals
are asked as before. `collection_reshape_receiver_other_struct_success` and
`collection_flow_reshape_receiver_other_struct` pin both sides.
`collection_flow_reshape_owner` pins what stays refused, by every route to the owner, and
`collection_flow_reshape_reffield_owner` and `collection_reshape_reffield_owner_success` pin the
view through a reference field (refused) beside the view through a by-value field (accepted).

**An enum** is a marked loan's container too. A reference narrowed from an enum to one
of its variants through a path others share, or from a `&mut` borrow of a local (an alias
loan; an `&imm` or `&uni` one excludes every other name)
(`FlagVariantNarrow`, `castSumNarrows`), or from a `&` borrow of a local made where it is
matched while a `mut` borrow of it made earlier is held (`FlagNarrowOwnBorrow`,
`pwNarrowAliased`: the `&` freezes the local against its own name only, and the refusal
names the `mut` borrow), is lent by `pwNarrowShared`: a loan of the place
the reference is read through, held
by whatever holds the narrowed reference (a pattern's hidden local, then the binding),
marked with the enum as its container where the place is shared (`pwShapeBorrow`), and
always where the place is in a `var` global (`loanPlaceInGlobal`, a global view as above:
`match &gl` is the only name this function has, and every callee has another;
`enum_flow_narrow_global`). A release is asked as a call is (`enum_flow_release_global`).
Nothing is frozen (`loanFreezeShared` is not called, so the loan stays an alias): the
enum may be read, and a field of the variant, or one the variants share, written, by
any name. What reshapes it is the whole value stored over, swapped, or reached by a
value holding it, in this function (`pwShapeStore`) or in a callee handed it
(`reshapeCall` as for a collection; `siTypeWriteHits` and `siWriteHits` ask only of the
whole value for an enum, `reshapeIsSum`); and the same name does it as another does, since
nothing freezes the place. The borrow a free function returns out of an enum is
lent and marked as it is out of a collection (`shapeChanging` of an enum is
`siSumHasPayload`). A conflict is reported where the holder is used again, as
`ErrorVariantReshape`, naming the narrowed binding and the change. A name that flow typing
narrowed ([narrow](../nodes/narrow.md)) is held by the hidden local `-narrow`, whose recast
is this narrowed reference: the message names the original name, which is the one the writer
sees go stale. A name narrowed by a test and read from its own storage, held by value or
through `uni` or `imm`, has no narrowed reference: where a `mut` borrow of it is held
at the test, a stand-in holds the same kind of loan and each use of the name as the variant is
a use of it. Where the name is a reference and the `mut` borrow is of the variable itself, the
stand-in also holds a loan of the variable, marked with the reference's type as an owner is
(`reshapeOwnerCont`), so that a store of such a reference over it, which points the name
elsewhere, is asked too (`pwNarrowName`; [narrow](../nodes/narrow.md), "A name narrowed beside
a `mut` borrow"). A shared name's stand-in holds that loan alone, and the making of `-narrow`,
or of a condition's own copy, is its use (`pwNarrowCopy`): the copy is made after the test, so
a later operand that points the name elsewhere is met there.

An answer is yes, no or not yet, as the inference of a shape-changing type is: a
callee whose body is not type checked yet answers not yet, counted in
`shapeUnsettled`. A walk that meets one withholds that verdict and sets
`flowShapeRetry`; `fnDclTypeCheck` queues the same walk (loans only) for the end of
type check (`shapeWalkDefer`), where `flowWalkFinal` makes an answer still not
settled yes. Callees never asked for (a folded method of a lent body is called
without being named: `conns.len()` is `Array.len(conns.view())`) are checked first
(`shapeDemandCallees`). A function whose only loan walk trigger is a borrow that
reaches no variable is gated by `FlowGateShape` (above) so that this reaches it.

A call that could reshape, met while a variable holds the marked loan, is a
pending conflict on the holder (`PendingShape`, `loanShapePend`) fired by its next
use as an ordinary freeze is, and reported at the call; met while the loan is in
flight, or when the borrow is handed to the very call (`out.append(x.view())`),
it is reported at once (`loanShapeNow`). `ErrorShapeReshape`. The holder of a borrow
a generator's `yield` handed out is the stand-in for the generator's caller ("A
yield"), which a call that could reshape the collection is reported against at the call.

A borrow a call hands out from an argument is followed the way a receiver's is
(`pwLentArg`, `pwLendRef`): an argument that is a reference to a shape-changing
type, whose parameter the result may hold a borrow of (`pwArgCarries`), is lent as a
method's receiver is — a loan of what it points at, made with the parameter's
permission and not two-phase — and the same two things follow: `loanFreezeShared`
freezes the path it was reached through, and `pwShapeBorrow` marks the loan where
that path is shared. This is a free function's argument, a method's beside its
receiver, and an argument of a call through a function value (a function reference, a
closure), whose parameter types are the function type's (`pwCalleeSig`): the callee's
signature is all the caller knows. The loan walk's readiness (`siNeedNode`) settles
the type of each such argument, as it does a receiver's. A call with several such
arguments lends each, whatever their number (the per-argument tables of `pwCallArgs` grow past
eight, row 1014). An operator is not lent from, and
a result that cannot hold the borrow (a number, `'static`) lends nothing; where the
signature names a lifetime for another parameter the loan is made but the result does
not carry it, so nothing is frozen. Which types are shape-changing counts a type's own
methods' receivers and its module's free functions, not a parameter of another
method or of a closure (`shapeinfer.c`).

**What a closure borrows is lent by its call** (`pwReachCaptured`, from `pwReachShared`
for the receiver of a closure's `()`). `fn() [c = &l] &i32 { &(*c)[0usize] }` hands out a
view of `l` by a method whose receiver is the closure, and the borrow `c` was made where
the closure was, marked for nothing, so a store through a `&mut` alias of `l` was let
through. For each borrow the receiver holds, whose referent is no borrow itself, each
container the referent owns that holds what the result (or the place stored into) may point
at is given a loan of the borrowed place (`pwReachLoan`'s own-container loan), marked for
the shape check. A reference a caller lent, captured by value (`[c = a]`), has no place
here: its loan is made one of storage the function does not own (`loanReachAsAlias`). The
types decide, not the body. A plain struct holding a borrow, whose method hands out a view
through it, is not followed, nor is a closure that stores from one capture into another
(its call has no argument for `pwCallStores` to ask about). Tests:
`collection_flow_reshape_lent_args`, `collection_reshape_lent_args_success`.

**A reference read from a place is lent by place** (`pwLentByName`). Where an argument is
not lent as above, but is a borrowed reference read from a place (a variable, a field, a
tuple's field, an element, what a reference points at, or any of these recast to a lesser
permission; not through a raw pointer) and its parameter is a `&` reference, it is lent as
`&mut *s` would be whenever the call's result carries a borrow or the call may store one
through another argument (`flowCallMayStore`): a free function's, a function value's, or a
method's argument past its receiver. So `pick(s)`, `pick(h.r)`, `pick(rs[0])` and
`grab(h.r, &mut out)` hand out a loan of what the reference points at. A reference copied
out of what a call lent (`out.push(src[0])`, `src` a list of them) drops that call's loans,
as a read of it does (`pwSlotRead`). Every argument is lent so, a `&mut Array[T]` parameter
(an unsized array reference, `ArrayRefTag`) lending its elements' type as the container; a virtual
reference is not. An owner reached through a `&mut` parameter (`pick(h.o)`, `h: &mut Own`, `o: Uni[Ui]`)
is marked on the caller's loan of `h`, which freezes nothing in this function, so `pwShapeStore` does not
take a store over `h.o.pads` as covered by that loan's freezing (`loanShapeIsCaller`): it asks the shape
check, which refuses it while the view is used (row 1014).

**What a call stores is handed out as its result is.** `grab(l, &mut out)`, `grab` storing
`&(*l)[0]` in `*out`, hands the caller a view of `l` as a return would. So an argument
is lent (`pwLentArg`), and a receiver's stand-in made, where the result carries
borrows *or* the call may store one into it (`flowCallMayStore`): another argument is a
writable way to a borrow that can end, at some depth (`pwStoreDepth`), to a place that can hold
a borrow into what the referent *owns* (`itypeMayHoldBorrowOwned`, which follows no borrowed
reference in it: `kids.push(c)` for a `List[&mut Node]` hands nothing of the list to `*c`), or
another argument is an arena. `pwCallStores` answers what was stored, by the signature's
lifetimes and the places' types, and a receiver's or a lent argument's loan among it is
followed as one among the result is (`pwRecvShapeLent`, `pwShapeLent`), after `pwShapeCall`,
so the call itself is not asked of what it hands out. `siNeedNode` settles the type of each such
argument as it does where the result carries borrows. A method's argument that is not its
receiver, and an argument of a call through a function reference or a closure, are not lent as
`pwLentArg` lends, only by place (above).

**A closure's capture slot is no way in** (row 990). In `insideHolds`, in every ask (of
owned storage, or of a borrow lent beside the closure), a closure struct's capture field is asked
about what it refers to (`insideHoldsCapture`), not the slot: the compiler alone builds the
struct, where the literal is written ([closure](../nodes/closure.md)), and the body cannot assign
the slot. So a callback capturing an `i32` by reference beside a structure holding `i32`s is
accepted, and a closure lent beside `self` (`take(self, m)`, `self: &uni Ed`, `m` counting in a
captured `&mut u32`) is accepted whatever types `Ed` reaches; it is refused when a captured
referent can hold a borrow of what was lent (`kept: List[&str]`). Three further rules
(`closureHoldsNoStoredBorrow`, `itype.c`): a captured parameter that holds a reference (`font: &Font`,
`atlas: &mut Atlas`) is asked by what it refers to, read-only or not (a shared owner such as `Rc[mut, Slot]` can be
copied out of a read-only reference and written through the copy: `lifetime_closure_lent_refuse_rccopy`,
`_fieldcopy`, `_letrc`, `_rcimm`); a captured variable that is not assignable and holds only
references to types that hold no borrow stores no borrow whatever types are lent beside the
closure, so a lent value reaching types the compiler has not seen is still accepted. A reference to
a function holds no borrow (a function has no environment, and a borrow of one is global), which is
why a `List`'s `*MemRegion`, four `&fn` fields, counts as none: no exemption by name, and
`loanStoredApart` gives the same answer. An assignable captured `var kept: &str` stays refused. A state
entry is a field like any other, and so is a captured variable whose type holds borrows. Where a
capture is the only way a call could store, and the result carries no borrow, the loan records it
(`loanStoreBy`) and a refusal of it gains a note at the literal naming the capture
(`loanStoreNote`). Tests: `lifetime_closure_lent_*`, `closure_construct_reject`,
`closure_capture_store_note`.

Tests:
`collection_flow_reshape_stored`, `collection_reshape_stored_success`.

**A result viewing through a reference variable lent to the call** (`pwViewLoans`, `loanMakeView`;
row 997). `peek(&r)`, `r` a `&uni Shape`, the parameter a `&&uni Shape` returning `&Shape`, hands
back a view of what `r` points at. The loan the `&r` made is of `r` itself, which a store through
`*r` does not meet (a place and its dereference are apart), so the inline form `&**m` was refused
(1425) and the call was not: `*r = Num(1000u64)` freed or replaced what the result was still to
read. So, for each near loan of the argument that the result may hold (`pwArgCarriesTo`, from
`lifeCarry`) and that is not a caller loan, the result is also given a loan of `*r` -- the
loan's place with `deref` set -- with the permission of the result's reference (read-only
otherwise), and each `&uni` referent struct the parameter holds (`pwUniReferents`) is noted on it
as a view through a reference (`loanShapeRefView`), so that, once `r` has a writable second name
(`&mut r`, `**m`), the shape check asks of a store or call by either name. A method's receiver
(argument 0 of a method call) is not asked: its reach is the receiver rule's. The loans (one per
view, `loanMakeView`, key `0x20000000 | n`) are carried by the result, so a field, an element or
another call's result reached from it holds them as it holds the result's own loans; a store
through `*r` (`ErrorFrozen`), or a store or call by another name of `r` (`ErrorShapeStore`,
`ErrorShapeReshape`), is refused while any of them is still to be used, and accepted after the
last use. The tie follows the signature: a parameter whose own borrow is unnamed lends nothing
to a result written as a reference with a named lifetime. `second(a: &&uni Holder, b: &'a
&uni Holder) &'a Holder` views through `*b` only, and a store through `*r` of the first
argument is let through. (`lifeCarry` alone would tie them: the unnamed lifetime is one name for
every parameter's, and `b`'s type makes it outlive `'a`.) Tests:
`lifetime_call_view_through_ref_refused`, `lifetime_call_view_through_ref_ok`.

**A result borrowed from what an argument reaches through a shared owner** (`pwReachShared`,
called from `pwCall` after the lending above). `first(&o)`, `o` an `Rc[mut, List[i32]]`, may
return a view of an element; the argument's loan is of the handle `o` alone, which a store
through another holder (`*o2 = List()`) never meets, so the view was followed by nothing. A
borrow written in place (`&(*o)[0]`) is marked with the containers it is into, and the call's
result is given the same, read from the parameter's type, not the callee's body: from the
referent of a borrowed parameter (a by-value parameter's held borrows only, what it owns
ending with the callee), through fields, elements, tuples, a shape-changing struct's raw pointers
that its public methods hand out (`pwPtrHanded`, below), an enum's
variants, held references and owners, every container on a way that passed an owner others
may write by (`Rc[mut]`, `Arc` where it is not a lock, or an argument already reached in one)
and holds what the result's borrowed types name (a trait: anything; a `str` and `u8` storage
each match the other): the collection or enum,
else the innermost owner (`reshapeOwnerCont`). A `Uni` or `imm` owner under a shared one
counts, being freed when the shared one is stored over; behind a lock or `opaq` nothing is
read. Each container is a second loan beside the argument's (`loanMakeReach`): an alias loan,
so it freezes nothing, with no storage of the function's own, marked at once and carried by
the result, so a result stored, passed on or returned through another function keeps it. The
referent's own type is left to the lending above where it applies (a method's receiver, a
reference lent by `pwLentArg`). A result naming no borrowed type gets none.
`flowGateShapeAsk` walks a function that makes such a call (`flowGateNamesBorrow`,
`flowGateReachesOwner`), so a view handed straight to the call that takes the other holder is
asked. Two containers of one type are not told apart, as everywhere here: a store through
another `Rc[mut, List[i32]]` is refused too, as it is for `&(*o)[0]`. Not followed: a result
whose borrow is hidden in a trait object it owns.
Tests: `collection_flow_reshape_shared_result`, `collection_reshape_shared_result_success`.

**A result borrowed from what an argument's referent owns** (`pwReachOwned`, from
`pwReachShared`). `pick(&mut ui)` may return `&ui.pads[0usize]`. The argument's loan is of
`ui`, which a `mut` borrow leaves writable by its own name (an alias loan: a store is let
through), so `ui.pads = List[f32]()` would free what the view points into. The same holds of a
borrow through a path other references share (a `&mut` or `&` parameter, `self`, two `&mut`
parameters that may be one). So where one of an argument's loans, near or far, is an alias loan
(`loanLeavesWriters`: a `mut` borrow of a place reached as `uni`, or a borrow through a shared
path), or a read-only borrow of a local that a `mut` borrow held now reaches too
(`loanBesideWriter`; below) -- neither counting a clone made beside another loan, which is held
with it -- the walk above is made again
with the lent referent itself counted as reached: each collection, enum and owner it holds, by
value too, that holds what the result's borrowed types name, beyond those already found past a
shared owner. What the types name here leaves out a collection's own block (`PwReach.ownblock`):
a `&mut Node` kept by a call is no view of a slot of the list of nodes its `Node` holds. Each is a loan beside the argument's own
(`loanMakeOwned`) which, unlike `loanMakeReach`'s, keeps that loan's place, marked for the
shape check; it is linked from no variable, since the argument's loan, held beside it,
already meets every access. So a store over the field (or over a struct holding it), a `push`
to it, and a call that could reshape it are refused while the result is used; a store to a
field that holds no such container (`ui.pad = 5f32`), a store into a field beside the lent
place (`&mut a.ui` lent, `a.other.pads` replaced) and reads are accepted. The type decides,
not the callee's body: a result that in fact points at an inline field (`&u.pad`) is held to
every container of its type the struct owns, and two such containers are not told apart. A
store through an argument is asked the same (`pwStoreReach`). A read-only borrow of a local
refuses a store made by the local's own name, not one made through a `mut` borrow of it taken
before (`let al = &mut b; let v = first(&b); al.pads = List[f32]()`), which a loan of `b`
alone never meets: where that `mut` borrow is held at the call, the read-only loan is given
these loans too. Being of a frozen loan, they leave a change by the very name lent to that
loan's own report (`loanShapeFrozen`, in `pwShapeCall` and `pwShapeStore`). A read-only borrow
with no such `mut` borrow, and an `&uni` borrow, need nothing here: their loans refuse the store
themselves. Nothing in a signature says that two references are distinct, or whether a result
points inline or into a list, so the type alone decides.

*Narrowed by what can alias the container (row 1041).* Where the argument is a `&` (a borrowed
reference, `pwIsBorrowed`) lent through a shared path, and the struct lent holds the container
by value in a field of its own and no other field reaches one (`pwFieldsAloneHold`: no field of
the lent struct, and no field of the container, reaches a container of that type another
way; not for a trait or a type with a base), the loan is given the lent struct as its owner
(`loanShapeOwnerSet`), as a view taken through the field is (`x.label.view()`). `reshapeCall`
then asks it by what `owner` asks: a call reshapes it by reaching the lent struct, or by a
reference or pointer that points at the container itself. A `List[f32]` that another struct
holds (an `Engine`'s `work`) is another value, and a call writing it is accepted while a view of
the lent `Voice` is held (`v.style()` of `v.pack`); a `&mut List[f32]` handed to the call may be
the viewed field itself, and is still refused. Row 1042's lending that follows the referent
(`followed`) sets the owner first, and is not overwritten. Tests:
`collection_flow_view_lent_other_struct_ok` and `_reject`.

**An owner is asked further.** What an owner (`Uni`, `Rc`, `Arc`, a program's region) points at
is freed by a store over the owner however deep the owner is held, as for a borrow written in
place (`pwOwnerLent`), so each owner the walk finds is also given such a loan:

- where the argument's own loan, a near one, is of a place reached through a shared path that
  writes by it (`loanSharedWriters`): `pick(a)` for `a &mut Uni[i32]`, `pick(&a.h)` for `a &mut
  Outer`, a `var` global's owner;
- where the lending follows the type lent (it changes shape), since that follows stores into its
  own fields (`pwStoreOverField`) and no owner held deeper, and a bare `Uni[i32]` field is no
  shape-changing place. So `a.get()` returning `&*self.x.u` refuses `a.x.u = ..`, `a.x = ..` and a
  call that could store over a `Uni[i32]`.

The loan beside is made of the argument's own loan of the place, which a reference handed by
name is lent for as above (`pwLentByName`). The walk
counts every owner of a trait object, whose contents it cannot see; one held below the
argument's referent is counted here only where the result is a trait object's or the trait could
give it (`pwTraitCouldGive`), so a `&mut Cell` returned from a `List[Cell]` holds no loan on the
`Uni[Counter]` in each cell. A type declaring `NoLoanMut` (an arena) never moves what it lends
and is given neither. The loans are by the owner's type, so a store over any owner of that type that may be the one lent is
refused, though the result in fact points at an inline field.
Tests: `collection_flow_view_of_owned`, `collection_view_of_owned_success`,
`collection_flow_view_shared_path`, `collection_view_shared_path_success`,
`collection_flow_uni_returned`, `collection_uni_returned_success`.

**What a call stores is marked as what it returns** (`pwStoreReach`, from `pwPartsStore`).
A store through a `&mut` place is a handing out, as a result is, so for each place a call may
store into, each other argument is asked what a result is asked, from its parameter's type,
with the place's contents (the referent of the place's parameter) where the result's type
stood. The loans are the argument's second loans again, one set per place (`pwReachLoan`'s
`store`), and are given to the place's holder after the call has been asked what it may
reshape (`pwStoreMarks`), so a call that replaces a list and then stores a view of the new
one is accepted, as one returning it is. An arena as the place (`arenaplace`) and the parts
of one value (`pwJoinStores`) are not asked.
Tests: `collection_flow_reshape_shared_stored`, `collection_reshape_shared_stored_success`.

**A trait object a function is handed** (`pwReachTrait`, wherever the walk above meets a virtual
reference: a parameter, a field or element within one, borrowed, or owned). The call is judged by
its signature, and a trait object's signature is its trait's public methods and fields (the
vtable's), a closure's its return type. The fields are walked as a struct's are, with their
containers. The methods are asked (`pwTraitHands`, `pwHands`) whether one can hand out something
the result could point at: what it returns, or writes through a `&mut` parameter, followed
through fields, elements, owners' referents and the traits those reach. A raw pointer is
followed, in a type reached through a borrow or that carries one, by the rule the walk above
uses (`pwPtrHanded`, below). If one can, the result is
given the unseen loan a virtual call's result has (below), under the trait. Nothing is followed
through `opaq` or a lock. Past 200 deep or 100000 types the answer is yes. `flowGateReachesOwner`
answers yes for every borrowed virtual reference, so such a function's caller is walked. A plain
reference to an open trait calls no method (`fnCallLowerTraitMethod`), so its referent is walked
as a struct is, field by field. Tests: `collection_flow_reshape_handed_trait`,
`collection_reshape_handed_trait_success`.

**A struct's raw pointers** (`pwPtrHanded`, for `pwReachWalkIn`'s walk of a shape-changing struct
and for `pwHands`). Safe code outside a type reaches its private storage only through its public
methods, so a raw pointer field is followed only as far as those methods hand out what it points
at: a `pub` method (not an inherited inline default) whose return type, or whose `&mut`
parameter's type, holds a borrowed reference to the pointer's type or to something the pointee
holds (by value, in an owner, array, tuple or variant, or behind a pointer of its own), or a
by-value value that carries a borrow and holds a raw pointer to one (a view). A `&str` counts as
`u8`, a slice as its element. A borrowed trait reference, or a signature not yet read, hands out
anything. `List`'s methods return `&T` and slices of `T`, never a `&MemRegion`, so `region` is
not followed, and a second block of another type a method lends (`names: *String`, `fn name(self:
&) &String`) is. The answer is kept per struct and pointee. A result type's own raw pointers
(`pwReachTargets`) are targets, as before. Code in the type's own module reads the private fields
and is checked by its own body. Tests: `lifetime_ptr_handed_direct_refused`,
`lifetime_ptr_handed_trait_refused`, `lifetime_ptr_unhanded_ok`.

**A downcast of a trait object** (`Loan.narrowed`, `Loan.hidden`, `pwHiddenLeaves`). A caller
can't see what a downcast reaches, so the body is checked: a borrow that passed a shared owner
from a narrowed trait object may not leave the function (returned, yielded, stored where it may
outlive the function, or handed to a call that may store it there) unless the trait's methods or
fields could give it (Error 1064). The marks:
- The value a downcast gives (a `CastTag` from a virtual reference to a reference) holds its
  loans marked with the trait (`loanNarrow`; a caller loan takes a second of the same part).
  A borrow made through a variable holding one carries the mark.
- A call's result from an argument that reaches a trait object is marked too where neither the
  trait's signature nor the parameter's own type (outside trait objects, `pwShows`) names what
  the result may point at (`pwTraitGivesAll`): the callee narrowed it, as `downcastRef` does.
  A type the parameter shows is left alone only if the trait object cannot hide it
  (`pwTraitMayHide`: a type that may be the trait, `pwMayBe`); where it can, the type says
  nothing of what the callee put in that place from the object, so the result is marked.
- What a call stores through another argument (`pwPartsStore`, a writable borrow or a value that
  holds one) is marked by the same question, asked of what the place stored into holds
  (`pwStoreReach`; `pwReachShared`'s `narrows`): the loans that argument gives the place are
  narrowed, as are the loans reached from it. A callee that downcasts and stores `out` or a
  field of `s` is held as `asHolder` is, through any number of helpers, each being judged by its
  own signature. A call with one argument has no other argument to store from, so a writable
  `&mut` argument is also asked about itself (`selfnarrow` in `pwPartsStore`): a struct that holds
  both the trait object and the place (`&mut Both` with `obj: &<Counter` and `got:
  Option[&Holder]`) has what the place holds marked, since the callee may fill `got` from `obj`
  (row 1039). Its type shows `Holder`, but the trait object may be a `Holder`, so the type alone
  no longer exempts; a trait no `Holder` meets (`collection_downcast_leaves_shown_success`) does.
  The exemption also needs the walked function's own signature to show the type (`pwSigShows`:
  some parameter of `pwCurFn` shows it, row 1186). A function's callers hold the owners of what
  they lend it by the types its signature shows, so a downcast's value of a shown type is
  covered whichever type the object is; a type only a local shows (a `Both` the function built
  from `None`) says nothing to them. This closes row 1039's known limit, a concrete type that
  owns the shown type and implements the trait (`Wrap` owns a `Holder`, possibly in a package
  whose include file shows no body to look for it in): no implementer is looked for. Not asked
  where the trait object was only met as one the argument alone owns (`PwReach.metuniq`: an owner
  reached with nothing shared on the way, a `Uni`): a downcast of it lies in storage the
  argument's own loan covers, so a caller that keeps its own servers in a `List` and lends one
  (`caps(lp)` in httpclient's `ownedlayers`, from coremodel's `originCaps`) is not refused for
  what the callee could store through `lp`. A borrowed trait reference, or an owner others hold
  too, still needs the signature.
  Tests: `collection_flow_downcast_leaves_local`, `collection_flow_downcast_leaves_xpkg`,
  `collection_downcast_leaves_param_success`.
- A marked borrow whose place dereferences an owner others may write through (`Place.ownwrite`:
  `Rc[mut]`, with no borrowed reference read since but a `&uni`) is hidden. So is the reach loan
  a call's result gets from a marked argument whose parameter type has a shared owner of its own
  to pass (`helper(c)`).
- Leaving: `pwTraitCouldGive` exempts what the trait's methods could hand out, or what its
  fields reach in the same container. A downcast's value that reaches several containers is asked
  of each (`pwHiddenStored`, row 1019: a copy of `pwReachConts`, since `pwTraitCouldGive` walks
  into the same list): one the trait cannot give is refused though another it can is offered.
  The exemption in `pwShapeCall` (a call that changes the very place the loan was taken by is the
  loan's own freezing: `pwShapeExempt`) is likewise applied to each container's answer, the
  loan's own and each of the trait's unseen ones, so one container's exemption does not stop the
  next from being asked.
Tests: `collection_flow_downcast_leaves`, `collection_flow_downcast_leaves_stored`,
`collection_flow_downcast_leaves_shown`, `collection_flow_downcast_leaves_two`,
`collection_downcast_leaves_success`, `collection_downcast_leaves_shown_success`,
`collection_downcast_leaves_two_success`.

**A result borrowed from behind a virtual call's receiver** (`pwReachShared`, argument 0 of a
`FlagVDisp` call: a method called through a virtual reference, a closure behind `&<fn`, a method
of a trait object an owner holds). The signature is the trait method's, and a trait names no
fields, so there is no list of containers to mark at the call. The result is given one more loan,
marked for the trait, holding the types its borrows may point at (`PwUnseen`, `Loan.unseen`; a
result that borrows a trait: anything), and each later store or call is asked about what it
touches. A store is asked whether the stored type holds, by value or by ownership, a collection,
enum or owner with one of those types in it, or owns a trait object (`pwUnseenStoreHits`; a
local owning reference stored over is not counted). A call is asked about each such container
that its parameters' types or a global reach (`pwUnseenConts`, `reshapeCall`), as well as about
the trait. So a result such as `&<Error`, which may point at a value of any type that is an
`Error`, is held against every store or call that could free a container its parameters reach.
**A global is a holder of what the result points at only if its type could hold it**: where the
result borrows a trait, a type in a global matches when it declares the trait or has a member of
every name the trait's vtable has a slot for (`pwMayBe`; a type may be made a virtual reference to
a trait it never names, and then takes none of its defaults), and what a global owns behind a virtual reference
of its own matches whatever its trait. So a `var` global of `Option[Rc[mut, Tcb]]`, `Tcb` no
`Error`, is nothing to `Error.report`. A global cannot be dismissed by who names it: the callee
asked is code behind a virtual reference, which may name any. **Row 1100:** what a global owns
through an owning reference (`Rc`, `Uni`, `Arc`, a lock's; not a borrowed one) does not count
(`pwMayHoldOfTrait`): a borrow into what an owner owns is refused where a caller takes it from the
global, so it is no way to what a `source` lends in a function made without it. A loan marked
`noholder` is not asked of the unseen containers either, nor is a reborrow through a reference
all of whose same-container loans are (`loanHasNoHolder`). A collection container that could
hold no value of the trait (a String's List beside a `&<Error`) is a `noholder` loan on its own
(`pwContHoldsNoTarget`). Tests: `collection_reshape_global_behind_held_success`,
`collection_reshape_global_behind_success`, `collection_reshape_report_{rc,uni}_success`,
`collection_flow_reshape_report_{rc,uni}_caller`. `flowGateShapeAsk` walks a function that makes a
virtual call whose result names a borrow. The refusal (`ErrorShapeStore`, `ErrorShapeReshape`)
names "a value behind a virtual reference": the trait's name says nothing of what is held, and a
closure's is made up. Its advice is to copy what is needed out of the result before the change,
there being no path of the caller's to make `imm` or `uni` (`loanShapeAdvice`). A closure called
directly needs none of this, its captures being known (`pwReachCaptured`, above). Tests: `collection_flow_reshape_virtual_result`,
`collection_reshape_virtual_result_success`.

**Row 1707: a call the checker cannot see into is assumed to reshape.** An unseen loan (the result of a
virtual call, or one the walk above marked for a trait) was asked of the containers a later call's
arguments reach by *type*, which a read-only `&<Trait` names none of. Now `pwShapeCall` marks such a
loan's notes `sharedpath` (but for a call made on the view itself, whose receiver carries the loan),
so `reshapeCallBody` asks the unmarked read-only virtual reference (`rcRecvRO`) as a writable one,
whether it is the call's receiver (`h.wipe()`) or passed in (`poke(h)`): the trait is the
container (`rcIsVirtualCont`), and the call, handed one, is `ReshapeUnseen`. A virtual call's
receiver lent as its own owner's (a trait object holding a second `Rc` of the owner that replaces it,
row 968) is asked by `flowGateLentAsk` and `pwShapeCall` (`reshapeAskVirtualRecv` = 1): a site that holds a `Uni[Trait]` or `Uni[fn]` and calls it through
`&mut self` or `&self` proves no single holder; it takes `&uni` from the owner down (httpconn, httpclient, actorhttp's
adapters), the trait's own methods staying `&`. The `self` of an async generator's body (the frame, `pwIsAsyncFrameSelf`)
is no shared path to its own locals: only the body reaches them, as under `opaq`; what a local holds through an `Rc[mut]`
is shared where that is read (`concurrency_async_frame_rc`). A closure BODY that calls a captured `Uni[fn]` is still
refused: the closure's own environment is reached through a `&` or `&mut` whose owner the body cannot see (there is no `&uni` for a closure's own self;
`trait_vref_owner_counted`). Under `opaq`
or a lock nothing is followed, and a reference marked `+ ShapeKeeping` is not asked. Tests:
`collection_flow_unseen_trait_object`, `collection_flow_unseen_other_type` (refused),
`collection_flow_unseen_success` (kept; the forms that need a `+ ShapeKeeping` mark are written with it). Not closed here: the marker side (a function value, or a
read-only held virtual that stores into a global; rows 1105, 1106, 1125): counting such calls in
`shapeinfer.c` refuses `TextError` and `ContextError` as `AnyError` in every program that imports
`collections`, since the trace and region hooks are globals reaching `List`/`String`.

What it does not follow: types are compared as types, so two `List[Pt]` are not told apart
(the point: it is never a proof of aliasing, only that nothing proves it absent);
which global a function writes (a borrow a `var` global could be is refused across a call that
reshapes its type through any global, or runs code it cannot read, even if the global it writes
is another: no per-function record of the globals it writes is kept, so this walk cannot say
which; the one walk that does look for a global written, `parallel each`'s check of the calls in
a loop's body (`parallelHelperGlobalsCheckAll`, [Block](../nodes/block.md)), follows only the
bodies it can read, and takes a virtual call, a call of a function value, an `extern` function
and a function of another package, whose bodies are not here, as writing nothing); and a raw
pointer inside a local this function owns is
counted as reaching what it points at (a local `List[List[Pt]]` handed writable
reaches a `List[Pt]` through its block), since nothing checks the convention that
a collection owns its block.

### GPU targets

On a GPU target (`flowGpu`, set from the triple before parsing) the loan walk
has a third client. A GPU types each pointer by the memory it points into, and
generation settles that from where each borrow came from, once every call is
inlined ([Generation](generation.md), section 7). SPIR-V's logical addressing,
and WGSL, cannot choose a pointer at run time (no select or phi of pointers),
nor keep one in memory. So whatever would give a reference more than one
origin is refused, **whatever memory its choices are in**, two locals as well
as a local and a global. Every function is walked for loans there
(`fnDclTypeCheck`), since no gate trigger stands for these checks.

**A choice is where paths meet and a value's near loans differ between them.**
Near loans are exactly where a value's borrows point, so two paths whose near
loans differ point at different places (`loanNearApart`). Three kinds of place:

- an `if`'s value, between its arms (`pwIf`), and a block's, between its
  `break`s and its end (`pwBlockExits`, `pwLoop`), reported at once, at the
  `if` or the block (`loanChosen`); and a function's returns, each against the
  first (`pwStmts`), reported at the return, so `fn pick(a &f32, b &f32) &f32
  {if c {a} else {b}}` is refused in its own body, wherever it is called
  from;
- a holder at a join (`pathJoin`), loop heads included: a pending conflict of
  its own (`loanChosenPending`, kind `PendingChosen`), fired at the holder's
  next use, as a frozen borrow's is, and dropped when the holder is reassigned
  whole. So `r = &a; ... r = &total; *r` in a straight line, and a reference
  declared afresh on each pass of a loop, are no choice;
- a call's result is none: it carries every loan its arguments do, near and
  far (`pathSetUnsure`), but the callee is held to the same rule in its own
  body.

Each is `ErrorGpuRefChoice`, naming the two places with where each was
borrowed, and, when one is a local and the other a global, that they are two
kinds of memory. A choice only read through is refused too, though LLVM would
make it a choice of value. A struct holding references is chosen as a
reference is: its near loans are its fields'.

**An array or slice whose elements hold references, indexed by a value known
only at run time** (`pwPlace`, `pwIsLitIndex`) is `ErrorGpuRefIndexed`
(`loanIndexedRefs`): such an array must break into separate values, which
only a literal or a named constant's index allows.

A global holding a reference, and recursion, are generation's to refuse,
where the module's globals and its calls are known.

### Candidates for a last use

[Jon 30 Oct: the last use of a counted local or parameter is a move; Arc parity
with Rust.] The main walk marks some counted reads as *candidates*
(`RefCountNode.cand`, "Moves and counting"); this walk decides them, as a
forward search for a use after the move, with the machinery the drop-flag
client has for a `uni` move and the loan client has for a move's conflicts, and
no second analysis. In the walk a candidate is walked as the move it would be:
`pwCandidate` sets the name use `pwCandUse`, and `pwPlace` then calls `dropMove`
for it as for a marked move (`FlagMoveOut`) and `pwPlaceValue` makes the access
`AccessMove`, its site the `RefCountNode`. A candidate *fails*, and stays a copy,
when

- a later read of the variable meets the state the move left (`dropUse`,
  `dropMove`, `dropPartUse` call `pathCandFail` before they refuse): this is
  every read after it on a path, a read in a pass of a loop after the pass that
  moved it (a variable declared outside the loop), a borrow of it, a field of
  it, a second candidate of it. The candidate that moved it last fails
  (`PathVar.lastcand`);
- the move conflicts with a live borrow of the variable that is used again
  after it, or with one carried by the call or value still being made
  (`loanUse`, `loanFlightAccess`: `pathCandFailAccess`). A closure holds the
  variables it names as borrows, so a closure used after the read fails it.

Whatever fails changes the states the walk had, so `flowPathWalk` walks the
function again without the failed ones, until none fails (each walk has fewer
open candidates: it ends). Only the last walk's releases are applied
(`dropWalkEnd`), and then `pwCandApply` turns each candidate still open into its
move: the `RefCountNode` leaves the tree and the name use is marked
`FlagMoveOut`. A walk that reports an error is not made again. The
walk's records of a seam or a generator's `yield` would be made twice, so a
function with either keeps its candidates as copies (`pwCandOff`). A
candidate in code the walk never reaches stays a copy.

What it cannot get wrong is a leak or a double release: a read after the
move is refused as a use of a moved value would be, and a candidate it
confirms is moved on every path that reaches it, with the variable's release
at the exit decided from the paths (the drop flag, where they differ). Cases it
does not make moves, by construction: a variable read by anything after (even a
borrow that ends at once), and any read that is not a bare name use of the
variable.

### Drop flags

[Jon 26 Sep: runtime drop flags, and conditional handling as a general flow
capability.] A value dies at the end of its scope, on the path that still holds
it. Whether a variable holds its value at one of its releases — a scope's exit,
or a store over it — may differ by path: moved on one branch, given a value on
one, hollowed on one, moved in an earlier pass of a loop. Such a variable
carries a hidden byte, its **drop flag**, which generation sets where its value
arrives and clears where it leaves, and the release tests it. Where every path
agrees, there is no flag, and the release is what it is, or nothing.

**The gate** (`FlowState.dropgate`) is set by the main walk at O(1) per state
change: a *tracked* variable — a local or a parameter whose value moves or has
anything to do as it dies (`flowDropTracked`; a match's binding stands for the
matched value's variable, `flowDropOwner`), or a local declared without a value
(no initializer, or `= undef`, which the parser reads as none) whatever its type (`flowDropTrackUninit`, from `varDclFlow`: a number, a
struct of plain data, a borrowed reference, a raw pointer, which could only ever
be uninitialized, never moved, and are otherwise untracked, as a local given its
value where it is declared is) — moved, hollowed or stored over
deeper in the conditional structure than it was declared (`flowDepth`: an
`if`'s arms and its later conditions, the right operand of `&&` and `||`, a
loop's body; `flowDropNote`), or moved or hollowed by only some of the values a
block or an `if` hands on; or by a swap whose left side's root variable stands
moved or hollow once both sides are loaded (`swapFlow`). A function the gate does not mark keeps the main
walk's lists, which are right for it: every change to a tracked variable is
on every path through its scope. That is what keeps the cost off a function
with no such variable, and its code byte-identical.

**What it follows.** Per tracked variable, on the current path, a set of what
it may hold (`PathVar.state`, `DropState`): its whole value, a hollowed one,
nothing because never given one, nothing because moved out. Its declaration
makes it uninitialized, and its initializer, its parameter-hood or a store over
it whole makes it whole; a name use the main walk marked (`FlagMoveOut`,
`FlagHollowOut`) makes it moved or hollow where the walk meets it; its scope's
end makes it nothing, so the paths leaving the scope agree. The state is logged
and joined as the loans are — a union — so it costs what the paths changed.
Beside it goes, for a variable that may be hollow, the set of moves that may
have hollowed it (`PathVar.hmask`, one bit for each move in `hollowall`, in
`hollowuse`'s order, the last bit for every one from the 31st on), set where
the walk meets a hollowing name use, cleared whenever the state loses
*hollow*, and logged and joined with the state. A name use that is none of the
listed ones sets every bit.

**What it records** (`dropExit`, `dropStore`, `dropPartStore`), at each release
the walk meets, for each variable that has anything to do as it dies: at an
exit — a `break`, `continue`, `return` or block end — what each variable the
exit releases (the declarations from the scope it leaves down) may hold, after
the exit's value is walked; at a store over a whole variable, what it held
before; at a store over a field or an element of a local's own value, what the
local held. Loop walks gather into one record (`DropSite`), the union.

**Uses it refuses.** A move, a read or a borrow of a tracked variable some path
reaching it moved, hollowed or never gave a value is
`ErrorMove` "may have been moved out" / "may not have been given a value"
(`dropRefuse`), once per site: a loop moving a variable declared outside it,
a read in a pass after one that moved it. A field or an element stored into a
variable some path gave no value, or moved out whole, is refused too
(`dropPartUse`): the whole variable is given a value first, as nothing tracks
its parts. A variable only hollowed is not: it still owns its allocation (the
store has nothing to release, `dropApplyPart`). The main walk meets only the
first pass of a loop, so a move in an earlier pass reaches the store here alone.
This holds for every type: a number
given a value in one arm of an `if`, a borrowed reference or raw pointer
dereferenced after one (`pwThrough` checks the variable the reference is read
from, which `pwDropUse` skips for a place reached through a dereference), a
struct's field, a variable a `match` arm or a loop that may not run left
unset. A `while` with a condition, `while true` included, keeps the condition's
exit; only a `while` with none is left by its `break` alone. A variable given
a value only after a read in source order is the main walk's ("has not been
initialized"). The main walk refuses what one walk
in source order sees.

**What it decides** (`dropWalkEnd`, once the walk reported no error). A
variable whose recorded state at any release holds two of *whole*, *hollow*,
*nothing* gets `VarDropFlag`. Then each exit's release list is rebuilt from the
records (`dropApplyExit`), last declared first, through the same per-variable
release the main walk uses (`flowVarRelease`): a variable holding nothing
there has no entry; one certainly whole or hollow its release as before; one
whose state is mixed its whole release, its hollow release or both, each in a
`DropFlagNode` naming the state it runs in. A variable the exit hands back is
exempt as before, unless a path to the exit moved it — a block or an `if`
handing it on, whose move its flag records. Each store is marked
(`dropApplyStore`, `dropApplyPart`): nothing held, `FlagFirstAssign` or
`FlagPartNoPrior`; certainly held, neither; mixed, `FlagDropTest`. A store
reaching a hollowed variable gets a `HollowNode` round its value, which a
mixed state marks `test`; one wrapped where no path is hollow is unwrapped.
A hollow release, at an exit or a store, is told of the moves that may have
hollowed the variable on the paths reaching it (the union of their masks,
`dropHollowMoves`), not of every move in the function: a move written after the
store, or hollowing a value stored since, is not among them, so what that move
took out is freed with the rest.

**Generation** (`genlDropFlagBegin`, `genlDropFlagSet`, `genlDropFlagIf`,
`genlDropFlagUse` in `genlalloc.c`; [Generation](generation.md), "Drop flags"):
an `i8` slot named `<var>.held`, stored `1` (whole) where the variable begins
with a value — its declaration, a parameter at function or inline-body entry —
and `0` where it begins without one; `0` at each marked move, `2` at each
marked hollowing, `1` after each store over it whole.

**Paths that hollow it by different parts** (Bug 69; `VarPartFlag`). Where
paths that left the variable hollow join with different sets of moves *taking
different parts* (`pathJoinParts`, `dropHollowShapesDiffer`: the same part
moved at two nodes is not different), the union in `hmask` would release a
part one path still owns. The variable is then flagged (`PathVar.partmix`;
`dropWalkEnd` sets `VarPartFlag` where a release sees it hollow), and its
flag holds, above the two low bits, one bit for each of the first five
hollowing moves and one for every later one (`genlDropFlagHollow`: the bit is
ORed in at the move; a store of `0` or `1` clears them). Every hollow release
of such a variable (`genlHollowReleaseRef`, with the flag's value, also for a
parked record's drop) tests the bits of up to four of its moves and is
generated for each combination (`genlHollowChoose`); beyond four, or in the
shared bit, a move is taken as having happened, which can leak but not free
twice. A variable with no such join has none of this, and its code is as it
was.

### A seam

**A thread-local's borrow ends at a seam.** A global's borrow is 'static and survives one, but a @threadlocal seen from an actor is the *current worker's* copy, and the continuation may run on another worker (Bug 87). So loanIsLocal counts a loan of a thread-local (loanIsThreadLocal) with the function's own storage, not with a global's: the seam ends it (ErrorFrozen, message naming the reason), and a store where it outlives the call, or a return, is ErrorEscape; a 'static position takes a global's loans only (loanOfGlobal excludes it).

An actor's behaviour may `await`: the behaviour is cut there, a **seam**,
where it returns to the actor's dispatcher to wait, and what it needs
afterwards waits in a continuation, a record, until the reply comes. A seam is
a return to the *dispatcher*, not to the author: the author wrote one method
with one scope, so what the author can see -- when a value dies and in which
order -- is what a method without the seam would do. Type check has placed it
already, in a behaviour, a method declared `async fn`; an actor's `fn` --
its `init`, its `final`, a synchronous helper -- holds none
(`ErrorAwaitPlace`), and an `await` on a behaviour returning nothing is
refused there too (`ErrorAwaitVoid`), so flow never sees either. Every rule
below is checked; what then becomes of the seams flow accepted is
`awaitSplitOrReport`'s, from `fnDclTypeCheck`. A behaviour's are **split**:
generation makes the behaviour's first half and a second half for each seam,
from what is noted here ([Generation](generation.md), "A split method"), when
each awaits a behaviour of an actor that returns a value
(`AwaitNode.message`, which type check set, sending it awaited), an
operation, an `actors.Awaitable[R]` started at the seam (`AwaitNode.awaitable`,
an I/O operation), or a future, an `actors.Future[T]` (`AwaitNode.future`),
whose answer calls the second half (`awaitParks`); or it is the end of a
`parallel each` written in the behaviour (`AwaitNode.par`, a statement following
the loop, [Block](../nodes/block.md), "Type check"), whose last piece resumes the
second half. The 'await' takes its
operand as a call takes an argument, so a future that copies is copied
(counted) and one that moves is moved. Under `--await-direct`, which is for tests, a seam
awaiting anything else is split too, handing its record straight to its
second half. Otherwise -- an `await` on anything else, which waits for no
answer -- each is refused (`ErrorAwaitNotFuture`, `awaitReportSeams`), the
message saying what its seam would carry. A behaviour's `await` standing where the split is not
built yet is reported so too, at the `await` (`awaitWalk`): in the index of a
place whose base is an expression holding a seam of its own (a seam in an
index of the chain is built, below), in the places of a compound assignment
storing its place's old value, and in an array's contents filled in memory;
and among the entries one `<-` appends that repeat, fill or loop
(`pwSeamVar`), whose receiver the rewrite borrows once, into a temporary that
is no holder, for all of them. (A seam whose record holds a traced reference is
built: the record waits in its actor's pending table, off the stack, and the
actor's own collector reaches it through the record's trace function
([Generation](generation.md), "A traced record").)

**Where a seam cuts inside a statement**, the rest of the statement runs after
it: `await e` is `t = e; await t`, and what is still to do once `t` is made is
the second half's first statement. A value made to the left of the `await`, in
the order the statement is evaluated, is made before the seam and travels in
flight (`two(x, await y)`). A place written to its left is reached again after
the seam instead, where it is a plain path (`awaitIsPath`: a variable, a field,
a dereference, an index whose index is a plain path or a literal, a lock's
guard made of one, or the actor's own handle made of one, which `self.m()`
sends through), so the walk takes the operands in the order generation makes
them: an operand list -- a call's arguments, a receiver among them, or a
literal's elements -- in `awaitOrder`'s order (`pwOrder`), a borrow of a plain
path or a receiver before the last operand holding a seam walked just after it
(`awaitReReached`); an index holding a seam before the place it indexes
(`pwPlace`); a swap's side holding a seam before the other (`pwSwap`); and an
assignment's value, made first, in flight while its place is walked when the
place holds a seam (`pwAssign`). A place indexed more than once, a slice's
bounds, both sides of a swap and a parallel assignment's places make all their
indexes first, one list in the order written: the arguments of every index of
the chain from the innermost holding a seam outward (`awaitChainLevels`), a
swap's left side's before its right's, a parallel assignment's value before
them all; `pwPreBegin` walks them, notes those indexes, and the walk of each
place (`pwPlace`) then leaves their arguments out, and the arrays are walked
after the last seam, so a local array read or written there is used after
every seam (`SeamLive`) and travels. A compound assignment whose operand holds an
`await` makes the operand first, into a local of its rewrite, before it
borrows the place (`fnCallOpAssgn`); so does a `<-` whose entries hold one: every
entry written up to the last holding it is made first into a local
(`contentsLowerEntries`), and the receiver is borrowed after them. What a call made cannot be made again:
a borrow or a place's base to the left of an `await`, made by a call or a
temporary, is `ErrorAwaitLeftCall` -- an operand in flight across a seam
that is no plain path (`loanSeamFlight`, from what `loanFlightPushOf` noted
of it), and a place's base or a swap's other side (`awaitWalk`).

A function holding an `await` is walked by the path walk for loans and drop
flags both, whatever the gates say (`fnDclTypeCheck`, from
`FlowState.awaits`, which the main walk fills); the main walk itself walks what
is awaited, which the `await` takes as a call takes an argument. At the seam
(`pwSeam`), after what is awaited is walked, in this order:

1. **Every borrow ends.** It is a scope ending, not a prohibition: each holder
   in scope (`pwSeamVar`) holding a loan that is not global
   (`loanNotGlobalIn`: a caller loan, or one of the function's own storage)
   gets a pending conflict of kind `AccessSeam` (`loanSeamPending`), which its
   next use fires as the ordinary `ErrorFrozen`, at the seam: "the borrow 'r'
   holds of '*self' (made at ..) ends at this 'await' ..., and 'r' is used
   again at ..". A holder never used again, or stored over whole first, is no
   error. Its death is a use where its finalizer may read the borrow
   (`pwHolderDies`), so a droppable holding one is refused at its scope's end.
   A loan an operand around the seam carries in flight -- `peek(v, await y)`,
   `v` a local holding a borrow -- is used after the seam by its call, and is
   reported at once (`loanSeamFlight`); a borrow of a plain path, or a
   receiver, is not in flight but made after the seam (above). The actor's
   `self` is the exception: the dispatcher lends it afresh to what follows the
   seam, so its own caller loan does not end; what was borrowed through it
   does, carrying that caller loan.
2. **Freezes lift.** The ended loans leave every holder's set
   (`pwGlobalOnly`), so what they froze may be moved from here on.
3. **What travels**, noted on the `AwaitNode` (`seamvars`, each variable's
   `SeamFlags`, joined over every walk of a loop): every variable used after
   the seam before it is stored over whole (`SeamLive`), plus every droppable
   (`itypeNeedsFinal`, `SeamDies`) still holding its value
   (`SeamOpen`, from drop flags' state: not moved out, not never given one,
   not the variable whose initializer holds the seam), used again or not. One
   hollowed there (a sole owner some of whose referent moved out, state
   `DropHollow` on some path) is noted `SeamHollow`: the record's drop releases
   it hollow, as its scope's end does, where it has no drop flag or its flag
   says hollow. The main walk (`flowSeamHollow`) lists, on the seam
   (`AwaitNode.hollowed`), each variable it finds hollow there with the moves
   that reach the seam: a move written after the seam, or before a refill, is
   not among them. A
   dead variable with nothing to do as it dies is left behind. Liveness is
   found forward as a frozen borrow's last use is: each variable in scope gets
   a live mark (`loanSeamLive`, kind `PendingSeamLive`), a pending entry its
   next use fires (`pathSeamLive`) and reports nothing; a store over it whole,
   or its scope's end, drops it. So any variable, not only a holder, may carry
   a pending entry, and `pwPlace`, `pwStore`, `pwSwap` and `pwScopeEnd` ask
   for one on every variable.
4. **A lock's guard** (the hidden owner a borrow through a lock permission
   reads through, a `permHeldKind` type, `SeamGuard`) gives its lock back at
   the seam, with its borrow, unless it has already (its borrow's last use was
   before the seam: its flag says); it does not travel.
5. **What the record holds dies as if the method were not cut**: the
   statement's temporaries, then the locals and the parameters, the last
   declared first. Nothing droppable is dropped early, so the order is the
   single-scope reading's.

A `'static` borrow -- one whose every loan is global -- does not end: it is
already returnable from a function, so it crosses as a value does. A lock
borrow never is: its loan is of the guard, a local.

### A yield

A generator's `yield` (`YieldNode`, `ir/exp/yield.h`) is a seam of the same
shape, walked by the same loan walk (`pwYield`, `pwYieldVar`) in a function that
holds one, whatever the gates say: `fnDclTypeCheck` walks it for loans and drop
flags (`FlowState.yields`) and then numbers its seams in the order written
(`yieldSplitRegister`). Its value is the result `next` gives; it is walked first,
and carries what a `return`'s value does: no borrow of the function's own storage
(`loanEscape`, `LoanEscapeReturn`) and none of the generator itself (below),
then each variable in scope is noted on the node (`seamvars`, the same
`SeamFlags`: holding its value, used after the seam, finalized as it dies, a
borrow that ends). Unlike an `await`, nothing is moved into a record, because the
variables that live across a seam stay where they are, in the generator's frame
(generation.md, "A generator"); and the rules differ in one place.

Whether a variable holds its value (`SeamOpen`, `SeamHollow`; `pwSeamHolds`,
shared with the `await`) is said only by a walk that follows drop states. A
function holding a seam is walked so first; the walk made again at the end of
type check, where a loan verdict waited for a body (`shapeWalkDefer`), follows
loans alone, and since notes are joined across walks it adds nothing to what a
variable holds. The linear walk lists the hollow owners on the `YieldNode` as on
the `AwaitNode` (`flowSeamHollow`, `YieldNode.hollowed`).

An `await` ends every borrow that is not global, for the actor's method returns
to a dispatcher and what the caller lent through `self` is no longer lent. A
generator's seam ends only the borrows of its own ground (`loanIsGenOwn`): of a
local (`loanIsLocal`), or into the generator itself, reached through its `self`
(the hidden receiver of `next`) without crossing another reference, where the
parameters it holds by value are. The generator is a value that moves between
the calls that resume it, so neither stays put. A reborrow through a reference
the generator holds (a parameter `t: &Tree`, whose referent is the caller's), and
what the caller lent through `self`, last across the seam. A holder of an ended
borrow gets a pending conflict of kind `AccessYield` (`loanYieldPending`), fired
by its next use as `ErrorFrozen` at the `yield`, worded for it. A lock's guard, or
a value holding a traced reference (`itypeHoldsTraced`), that would stay in the
frame is refused at the `yield` (`ErrorGenFrame`): the lock would be held while the
generator waits, and the collector finds a traced reference by the stack, not by a
struct. A guard dies by giving its lock back, so the seam itself judges it
(`pwYieldVar`). A traced reference need not have anything to do as it dies, and that
it is used after the seam is only known at that use (`pathSeamLive`), so it is judged
when the walk has ended (`pwGenFrameJudge`), over the facts joined from every walk of
each seam and by the test generation's frame plan makes (`genlGenPlan`). A generator's
parameters and its receiver are declared fields of the struct, and are not refused.

A two-way generator's `next` parameter is brought afresh by the call that resumes each
`yield`, so both walks treat it as whole after the seam (`FlowState.stepin`, `pwYield`):
the refill the parser wrote there reads it, whatever the pass before moved.

Whether a generator may cross threads asks the frame as well as the fields:
`itypeStructThreadBound` reads the kept variables (`yieldFrameVars`, the seam facts
`yieldFrameKeeps` selects) once the step has been walked (`GenInfo.flowed`). Before
that the answer is not settled, so a generic's `Sendable` bound and a message's check
are judged at the end of type check.

What the value hands out carries, apart from the loans of the generator's own
ground, goes to a stand-in for the generator's caller (`pwYieldCaller`, a
temporary-named variable of scope 2 that nothing ends, made once per walk), which
holds the union of every `yield`'s on the paths reaching a point, joined like any
variable's. The caller may keep a value handed out for as long as the generator
lives, so the body is held to what it handed out as if a local held it to the end
of the body, including the walk of a loop's next pass. Its difference from a local
holder is that it is always used again: an access that conflicts with a loan it
holds (`loanPend`), or a call that could reshape a collection one points into
(`loanShapePend`), fires the conflict at once (`loanYieldHolder`,
`ErrorFrozen`, `ErrorShapeReshape`, worded for it), at the change. The conflicts
are the ordinary ones, so a loan of a source reached through a shared path
conflicts only where it would for a local: a method returning a borrow into a
container that changes shape freezes the place it was reached by (`loanFreezeShared`),
and reads, a write to another field and a write to a container that does not change
shape pass.

A parameter of a generator is a field of the struct that is the generator, named
by its bare name in the body as a method names its fields: the body may borrow it
or copy it, or write one declared `var`, but a move out of it is refused as a
move out of a field is, worded for it (`flowRefuseMoveField`).

### An init's self

An init's `self: &new` (`fnDclIsInit`) is a reference to memory that holds no
value until the init writes one, and that the construction running the init
holds once it returns (doc/manual/rec-methods.html#initfinal). Flow holds it to that
with one flag and one context:

- **`VarUnfilled`** is set on `self` as the init's flow begins
  (`fnDclTypeCheck`) and cleared by `*self = value` (`flowNewSelfFill`, from
  `assignFlow`, after the value is walked, which marks the deref
  `FlagFirstAssign` so generation finalizes nothing as it is replaced). It is
  joined by union like every flag, so a store on only some paths, or in a loop
  that may not run, leaves it set. Fields are not filled one at a time: flow
  tracks the whole value, as it does a variable's.
- **A use through `self`** -- the deref of `*self` or `self.x`
  (`derefFlow`, `assignFlowLvalReads`), a method's receiver (`fnCallFlow`),
  and an actor's state handed to its `<Actor>.self'`, which `selfactor` and
  `self.m()` lower to (`actorOfSelfFn`) --
  sets `flowThroughSelf` around the walk of the name, and `nameuseFlow`
  refuses it while `VarUnfilled` is set; `nameuseFlowBorrowed` refuses a
  borrow of a place through it the same way.
- **Any other use of `self`** -- passed, copied, stored, returned -- reaches
  `nameuseFlow` without the context and is refused filled or not, since the
  reference would outlive the init.
- **Every return** asks whether `self` is filled (`flowNewSelfReturn`, from
  `blockFlow`'s return arm); the body's last return is one
  `fnImplicitReturn` wrote, with no place of its own, so it is reported at
  `self`, once.

All four are `ErrorInitSelf`. What is not checked: a method called on a filled
`self` may do with its own borrowed self what any method may, and a store of a
filled `self`'s fields is an ordinary store.

`self` is never drop-tracked (`flowDropTracked`, by `flowNewSelfVar`). It is a
`&new` reference, so the use that hands it to a method or to `<Actor>.self'`
reads as a move to the move rules, and `nameuseFlow` returns before it looks at
the moved flags. A tracked `self` would have run right until a use stood in an
`if`, a `while` or a `match` arm: the use deeper than the declaration opens the
drop walk for the function (`flowDropNote`), and the walk then honours the
move marks, refusing the call (and any later use, the actor's own fields
included) as 1048 "may have been moved out". Fill and use are tracked by
`VarUnfilled` alone, on every path shape.

### A tie the body does not need

A signature naming no lifetime ties every borrow in it together (the unannotated
rule above), and each caller is held to the tie. The walk reads the body
anyway, so it can say when a parameter's tie binds callers for nothing
(`WarnLifetimeTie`, never gating; `pwTieWarn`, at the end of `flowPathWalkOnce`).
`pwNoteReach` records, as the walk goes, which parameters' caller loans reach a
`return` (`PwReachReturned`) or a store into another parameter or into a holder of
one (`PwReachStored`, from `pwStoreApart` and `pwStoreInto`), each parameter's
loans mapped back by `loanViaVar`; a reborrow through a parameter carries a place
loan rooted at it. A parameter that carries a borrow and was reached by neither
is warned of when the tie binds a caller: the result carries an ending borrow, or
another parameter is a writable borrow whose pointee does. The message spells the
signature that separates them (`pwTieSpell`, from the source text) when the
result alone is tied and nothing was stored, and words it otherwise.

It is silent where it cannot be sure or the signature is not the author's:

- a signature that names any lifetime (`lifenamed`), which is also how to silence it;
- a generic function, an instance of one, a method of a generic type, a method
  implementing a trait (`pwTieMethodBound`), a closure, an extern or inline
  function, a function with no body;
- a function in a package other than the one compiled (`flowOwnDir`, set by
  `doAnalysis` from the root file's folder), so a package's own build reports its
  own signatures once;
- a walk that met a raw pointer (`pwTieBlind`): a value of pointer type read, or a
  cast to or from one. A borrow made from a raw pointer has no loan to follow, so
  a parameter the body in fact returns would look unused;
- a walk made again, a generator, or seams.

A function the walk is not made for (it neither returns a borrow nor stores one)
is never examined, so a tie it holds unused goes unreported.

The refusal of a caller names the signature in turn: where a call to a function
naming no lifetime, with more than one borrow in its signature, was passed the
borrow that made a loan and returns a result carrying one, `pwCall` marks the loan
(`loanTiedBy`, `loanTiedAt`), and `loanReport`, `loanFlightAccess` append
`loanTieNote`: the signature as written and that a lifetime name would separate
the borrows. A loan the borrow expression of the argument itself made is marked;
one reached through a variable that held it is not.

## 7. What it decides, and what it does not

| Analysis | In flow? | Enforced | Not enforced |
| --- | --- | --- | --- |
| **Move / ownership** | yes | `ErrorMove` on use or borrow of a moved-out or uninitialized variable, and on a field or an element stored into one never given a value or moved out whole (Rust's E0381 and E0382 lines); move out of a field, or of an element of an array held by value or by a sole owner, or of a global, or out through a borrowed or a shared owning reference or a raw pointer (outside an `@intrinsic` body: `mem.readRaw`'s), refused; a use some path reaching it moved, hollowed or never gave a value (a loop's earlier pass included), by the path walk | |
| **Escape / lifetime** | representation in type check, enforcement here and in the loan walk | storing a bare borrow into a global or through a reference into a longer-lived place, by assignment or by either direction of a swap; any value — bare borrow, struct, `Option`, `Rc` owner, call result, a variable that was given a local's borrow — returned, or stored where it may outlive the function (a global, what a parameter or a copy of one points at, an `Rc`'s referent), or handed to a call that may store it so, while it holds a loan of the function's own storage (the loan walk); returning a borrow of a local, or a local initialized with one, its type declared or not; returning or storing outward a borrow of a by-value parameter, of `self` by value or through an owner passed by value; storing a borrowed parameter's borrow into a global, bare, read through a `&mut &T` parameter, held by a by-value parameter or carried inside a value; a returned `if`, `match` or block, arm by arm, and one used as a value carrying its shortest arm's lifetime; an owner handed back, or stored, as a borrow; a borrow through a borrowed reference held in a local, which has that reference's lifetime; a borrow arriving through a call's result, singly or as one of several values destructured into lvals, each carrying the narrowest argument borrow's scope; a `&mut` or `&uni` argument (a method's receiver included) to a place that can hold a borrow — `&T` itself, a struct with a borrow field, an `Option` or `List` of borrows, a slice of them — where that place would outlive another borrow passed with it; a borrow coerced to another reference type, whether widened to a base trait's reference or made a virtual reference; with lifetimes named on a signature or a struct, a caller's borrow returned, or stored where a parameter points, as a lifetime its part does not flow to by the `where` clause's order, a struct's field by field, and a borrow not global handed to a `'static` parameter; a type parameter's lifetime bound, by the order an instance's signature carries, a `'static` one's argument checked global; what a virtual reference bounded by `'a` points at holding a borrow not known to last `'a`, returned or stored through `*p`; a value holding a borrow not known to be global made an owning virtual reference, which is bounded by `'static` | a borrow captured; a lifetime bound on a generic type's parameter, or of a lifetime but `'static` on an owning virtual reference, and invariant lifetimes; a struct's tags are dropped wherever a value leaves it, and after a call that may move a borrow between its slots, so what it holds is then kept as one; a store through a reference a call returned, or one read through another, to a local struct of a self-similar type (a list node) holding the caller's borrows is refused |
| **Freezing** | the loan walk, on a gated function | a borrow held in a local, bare or inside a struct, enum, `Option`, array or list, and its copies, freeze the source until the last use (a finalizer that may read it, at the holder's death, included), and so do a borrow a call returns, of every argument, and one a call or a store through a reference puts into a local (from a `NoLoanMut` or `NoLoanRead` container, only its life): `ErrorFrozen` at a change, a move, a conflicting borrow, the source's end, and, under a mutable borrow, a read — for a source reached as `uni`; for one reached through a shared path, only its owner's move, replacement or end, a change or mutable borrow of the owner where it is held, and an `&uni` or `&imm` borrow, but for a borrow a method of a container that changes shape (`ShapeChanging`, declared or found) returns, which freezes the path it was reached through as a local's does | an element borrow of a container that changes shape through a shared path, when the change comes through another name or a call that might make one (part (b) of the rule; not built); two copies of one `&mut`; a global a callee changes |
| **De-aliasing / drops** | flow decides, generation executes | scope-exit release of owning refs, of drop-fn structs and enums, and of tuples and arrays holding what finalizes or owns, from a jump down to the block it names; the previous value's release at a store over a variable, a part of one, or a place reached through a reference; each on the paths that hold the value, by a drop flag where they differ; a temporary's at the end of its statement, condition or operand, newest first, hollow where a value moved out through it | an array an element was moved out of leaks the rest; a temporary a borrow or a pointer made from it may outlive is kept, and leaks — see Hazards |
| **Permission** | `MayWrite` and `MayRead` | `ErrorNoMut` on assignment and swap; `ErrorNoRead` on a read through a reference — a dereference, an index, or a field of a virtual reference | `MayAliasWrite` and `IsLockless` are populated and read nowhere; `RaceSafe` is read by the thread check, a type check question (`refThreadBinds`) |
| **Initialization** | yes | `ErrorMove` "has not been initialized"; for any local declared without a value (`= undef` is that declaration), of any type, "may not have been given a value" where some path did not (the path walk); a read, a borrow — `&c`, `&mut c`, a method's receiver, a field's borrow — and a field or an element stored into the variable are all refused until the whole variable holds a value on every path | per-field initialization: the whole variable is given its value first; the unused-variable warning in `flow.h`'s header does not exist |

Everything else about permissions is type check's: `permMatches` in
`borrowTypeCheck`, and variance in the reference matchers.

### Diagnostics

| Code | Site | Condition |
| --- | --- | --- |
| `ErrorInvType` | `flowHandleMove`, `flowResultMove` | move out of a global variable |
| `ErrorMoveOut` | `flowHandleMove`, `flowResultMove` | move out through a borrowed reference, or through a shared (aliasable) owning one |
| `ErrorMoveRawPtr` | `flowHandleMove`, `flowResultMove` (`flowRefuseMoveThrough`) | move out through a raw pointer — `*p`, `p[i]`, a field list `(*p).(a)` — outside an `@intrinsic` function's body; the message names `mem.readRaw(p)` |
| `ErrorMoveField` | `flowHandleMove`, `flowResultMove` (`flowRefuseMoveField`) | move out of a field — a struct's or a tuple's — or out of what is reached through one |
| `ErrorMoveElem` | `flowHandleMove`, `flowResultMove` (the `ArrIndexTag` arm of `flowMoveSource`; `flowRefuseMoveIndexed` there and in the `DerefTag` arm) | move out of an element of an array held by value — a variable's, a parameter's or a temporary's — or of the array a local or temporary sole owner points at; of a slice's element or of an array reached through a borrow; of the place a type's `[]` lends |
| `ErrorInvType` | `assignBorrowLifetimeCheck`, from `assignlvalrtype` and `swapFlow` | lval — a global, or a place reached through a reference — outlives the borrowed reference stored into it, or swapped into it |
| `ErrorNoMut` | `assignlvalrtype`, `swapFlow` | no write permission |
| `ErrorNoRead` | `flowLoadThroughRef` | no read permission on the reference a dereference, an index or a virtual-reference field reads through |
| `ErrorMove` | `nameuseFlow`, `nameuseFlowBorrowed` | read or borrowed (`borrowFlow` walks the borrowed place to its variable): uninitialized, or moved out |
| `ErrorMove` | `assignlvalrtype` | a field or an element stored into a variable never given a value, or one whose whole value was moved out |
| `ErrorMove` | `dropRefuse`, `dropPartUse`, from the path walk | a tracked variable moved, read or borrowed where some path reaching it moved or hollowed it or never gave it a value; a field or an element stored where some path gave the variable none, or moved it out whole |
| `ErrorEscape` | `returnFlowEscape` | returned borrow outlives the local it points at |
| `ErrorEscape` | `loanEscape`, from the loan walk's `return` and `pwStoreEscapes` | a value returned, or stored where it may outlive the function, carries a loan of the function's own storage; or one stored into a global carries a caller loan |
| `ErrorCallEscape` | `pwCallStores` (the loan walk) | a `&mut` or `&uni` argument, a receiver included, or a writable borrow one reaches, points at a place that may outlive the function and can hold a borrow, and another argument carries a borrow of the function's own storage, or one the caller lent of a lifetime not held there |
| `ErrorCallEscape` | `loanEscape`, from `pwCallStores` | another argument carries a loan of the function's own storage, and a `&mut X` argument, or a writable borrow reached from one or held by a struct argument, reaches a place that may outlive the function |
| `ErrorCallEscape` | `loanEscape`, `loanSelfStore`, `loanApart`, from `pwJoinStores` | the same, of the parts of one value: a literal's values, a closure's captures, a value stored in or swapped into a field of a local aggregate and what the aggregate holds (`LoanEscapeJoin`) |
| `ErrorEscape` | `loanApart`, from the loan walk's `return` and `pwStoreEscapes` | a value returned, or stored where a parameter points, carries a caller loan of a lifetime flowing to none the result, or what that parameter points at (the field, for a struct declaring lifetimes), holds (named lifetimes) |
| `ErrorEscape` | `loanNotGlobalStatic`, from `pwStaticOnly` | a value given to a place whose type holds borrows but only `'static` ones (a literal's field, a store, a local's initializer) carries a loan that is not global |
| `ErrorCallEscape` | `loanApart`, from `pwCallStores`; `loanNotGlobal`, from `pwStaticArgs`; `fnCallStaticArgs` | a call may store a caller loan where a parameter points at nothing of a lifetime it flows to; an argument for a `'static` parameter carries, or is, a borrow that is not global |
| `ErrorLifetimeBound` | `loanNotGlobal` and `loanNotBound`, from `pwStaticArgs`; `fnCallStaticArgs`; `loanNotBound`, from `pwBoundHolds`; `loanNotBoxable`, from `pwValue` | an argument for a part a type parameter's `'static` bound makes global, or for a parameter `&<Trait + 'static`, carries, or is, a borrow that is not global; a value returned or stored as a virtual reference bounded by `'a` holds a borrow not known to last `'a`; a value made an owning virtual reference holds a borrow not known to be global |
| `ErrorFrozen` | `loanUse`, for a conflict `loanAccess` recorded; `loanFlightAccess`, `loanFlightActivate` | a source read, changed, moved, borrowed or ended while a borrow of it that forbids that is still to be used; reported at the access, naming the borrow (or the method that returned it) and its next use. Or, at once, an access conflicting with a loan an earlier operand of the same call or literal carries (a view or an element borrow, or a call returning one, then a `&mut` of its source: `both(s.view(), &mut s)`), or a two-phase receiver conflicting at its call with what another argument carries. Where the borrow is carried by the result of a call to a function naming no lifetime and taking more than one borrow, the message adds that signature and that a lifetime name would separate them (`loanTieNote`) |
| `WarnLifetimeTie` | `pwTieWarn`, from `flowPathWalkOnce` | a function with a body and no lifetime named, whose signature ties a borrowed parameter to its result or to another parameter, while its body never returns that parameter's borrow nor stores it ("A tie the body does not need"); never gating |
| `ErrorFrozen` | `loanUse`, for a seam's `AccessSeam` conflict; `loanSeamFlight` | a borrow that is not global, held at a seam (`await`) and used after it, reported at the seam where it ended; or one an operand around the seam carries in flight, a plain path |
| `ErrorFrozen` | `loanUse`, for a generator seam's `AccessYield` conflict | a borrow of a generator's own ground -- one of its locals, or of a parameter it holds by value -- held at a `yield` and used after it, reported at the `yield`; and, from the stand-in for the generator's caller, a change to a place a borrow a `yield` handed out points into, reported at the change |
| `ErrorGenFrame` | `pwYieldVar`, `pwGenFrameJudge` | a lock's guard, or a value holding a traced reference, that would stay in a generator's frame across a `yield`; or, in generation, a `yield` where a temporary of an enclosing statement is still to be dropped |
| `ErrorMoveField` | `flowRefuseMoveField` | among the rest, a move out of a generator's parameter, a field of the value it is |
| `ErrorAwaitLeftCall` | `loanSeamFlight`; `awaitWalk`, from `awaitSplitOrReport` | a borrow, or a place's base or a swap's other side, written to the left of an `await` in its statement and used after it, made by a call or a temporary: only a plain path is reached again after the seam |
| `ErrorAwaitNotFuture` | `awaitReportSeams`, from `awaitSplitOrReport` | an `await` every seam rule accepted, in a behaviour flow found no error in, on something that waits for no answer -- not a behaviour's reply, a future or an operation (without `--await-direct`): refused, the message naming what its seam would end, give back, carry and leave |
| `ErrorUnbuiltAwait` | `awaitReportUnbuilt` and `awaitReportIn`, from `awaitSplitOrReport`; `pwSeamVar` | in a behaviour that is split, an `await` standing where the split is not built (an index whose place's base is an expression holding a seam, the entries of one `<-` that repeat or fill a value, an array's contents filled in memory) |

A value an array's contents or `n of x` repeat is evaluated once per element,
so the ordinary move rule judges it: the loop `n of x` lowers to is walked as
any loop, and an array's contents copy the expression into each element
([fncall](../nodes/fncall.md), "The list after `<-`"). Past 16 elements they
copy it twice, the second copy filling the rest in a loop, so a variable moved
into the first element is refused once, at the second, and not again for each
later one.

## 8. Contract

**Before flow runs:** name resolution succeeded program-wide; this function's
signature and body type checked cleanly; every expression has a resolved
`vtype`; lowering is complete; `RefNode.scope` and `VarDclNode.scope` are
populated; regular blocks already end in a jump but loop blocks do not; globals,
parameters and fields already carry `VarInitialized`.

**After flow, for a function that ran it:** every block ends in a node carrying
a `dealias` list; every recognized counted acquisition has a `RefCountNode`; every
first-assignment target carries `FlagFirstAssign`; every temporary whose death
does something is a `TempNode` where it is read or thrown away. The loan walk adds nothing to
the tree; the drop-flag client, where it ran, rebuilt the lists of the exits it
met and set the store marks from every path's state.

**What generation relies on.** `genlBlock`, `genlBreak` and `genlReturn` call
`genlDealiasNodes` and do no analysis of their own. If flow did not run, the
lists are NULL, `genlDealiasNodes` returns immediately, and **nothing is ever
released** — there is no fallback. Likewise, without `FlagFirstAssign` every
first assignment to an uninitialized owning variable releases garbage, and a
reassignment after a move releases what the new owner holds: `genlStore`
releases an lval's previous value — an owner, or a value that finalizes, dying
in place — whenever the flag is absent. `assignlvalrtype` sets it when the
variable is not `VarInitialized`, or is `VarMoved` or `VarHollow`, at the
assignment, or the drop-flag client from every path; for a hollowed one, the
`HollowNode` wrapped round the stored value is what releases the old
allocation. A variable with `VarDropFlag` needs each marked move of it
(`FlagMoveOut`, `FlagHollowOut`) generated as a load of its name, where
`genlDropFlagUse` updates the flag. A split method's record is built from each
`AwaitNode`'s `seamvars` ([Generation](generation.md), "A split method"): a
variable `SeamOpen` and `SeamLive` or `SeamDies` travels, so a variable used
after a seam and noted dead there reads garbage in the second half, and a
droppable noted as holding nothing is never finalized. A match's binding by
value is untracked, so it is always noted `SeamOpen` whatever its owner holds;
the record takes its owner's state instead, not the binding's.

## 9. Hazards

- **The gate is what keeps the main walk's lists right.** They are built from
  the state along one walk in source order, which is every path's only where
  no tracked variable changes deeper than its declaration and no block or `if`
  hands a value on from some of its paths. A new way for a variable's state to
  change must note it (`flowDropNote`, or set `dropgate`), or its function's
  drops are decided on one path's state. The same holds for what ends a path:
  an arm a `break` or `continue` ends is left out of its `if`'s join, which is
  safe only because whatever it changed of a variable declared outside the arm
  changed deeper than the declaration, and so gated the function.
- **The state after a loop reads "wrote nothing" from the first pass.** A
  `break`'s record holds what its path wrote in the first pass; a variable it
  holds is taken at that state, though a later pass may reach the `break` by a
  part of the path that did not write it, still holding the head's state (one
  arm of an `if` gives it a new value, the other does not). The main walk may so
  take as held after the loop a value some path moved; the path walk, which that
  move gated, refuses its use. A new way for a variable's flags to be set must go
  through `flowVarSetFlags`, or a loop takes a path that wrote it for one that
  did not.
- **A move the main walk makes must be marked where the value leaves**
  (`FlagMoveOut`, `FlagHollowOut`), or the path walk and the drop flag do not
  see it. A name use shared by several places in the tree cannot be marked:
  the match's own variable is the one known (flow.c, `flowMoveSource`).
- **A seam's live mark rides on any variable, not only a holder.** A new place
  the path walk meets a use of a variable must fire `loanUse` where the
  variable carries a pending entry, holder or not, and a new place it is
  stored over whole or ends must drop that entry; otherwise a seam's record
  (§6, "A seam") misses what is live after it, or keeps what is dead.
- **A hollowed variable reassigned by a destructuring of one value**
  (`b, x = pair()`) leaks its old allocation: `assignMultRetFlow` has no single
  value to wrap a `HollowNode` round, so it takes the moved variable's path
  (`FlagFirstAssign`, nothing released).
- **A new place a value is consumed without being taken must call
  `flowTempRead`**, or a temporary there is never finalized; and a new place a
  value is taken must not, or it is finalized under its new holder.
- **`flowIsLvalRead` is not `iexpIsLval`.** They disagree on recursion into
  `objfn` and on string literals. Do not substitute one for the other.
- **`fnCallFlow` flows `objfn` only when it names a variable** (`nameuseFlow`),
  which is how a call through an uninitialized function-reference variable is
  reported. A callee reached any other way is not walked here.
- **`flowLoadValue`'s `default:` arm reports `ErrorUnreachable` and stops.** An
  unhandled tag therefore fails the compile rather than passing through it —
  passing through would mean no move check, no alias injection and no
  initialization check for that value. Whether any tag reaches it is
  unestablished.

## 10. Code pointer map

| File | Function | Purpose |
| --- | --- | --- |
| `ir/stmt/fndcl.c` | `fnDclTypeCheck` | the only entry point; the per-function error-delta gate; `FlowTimer` round `blockFlow` and the path walk under `-V 1`; the path walk on a function either gate marked, or holding an `await`, or on every function on a GPU target, `blockFlow` having found no error in it; each accepted seam split or reported not built (`awaitSplitOrReport`); `flowGateCount` after it |
| `ir/flowpath.c` | `flowPathWalk`, `flowPathPrint` | the path walk (§6): its entry, for loans, drops or both, and its `-V 2` tallies |
| | `pathSetFacts`, `pathSetState`, `pathRollback`, `pathDelta`, `pathJoin` | the state per path: set a fact (loans, or a drop state), recording the old one; undo to a fork; what a path changed; join paths |
| | `pwValue`, `pwPlace`, `pwThrough`, `pwBorrow`, `pwLend`, `pwOwnedLent`, `pwStore`, `pwSwap`, `pwRefTarget`, `pwVarDcl` | the walk's dispatch: what each node accesses, which holders it uses, what loans its value carries (`pwRefTarget`: the place a reference points at, for a dereference and for a swap's `&uni` side) |
| | `pwStoreInto`, `pwStoreLands`, `pwPlaceLevel`, `pwCallStores`, `pwStoreTarget`, `pwLendSite` | a store into a holder or through a reference, the holders where it lands, and what a call may store through a `&mut X` argument or any writable borrow it reaches |
| | `pathSetLoansAs`, `pathSetUnsure`, `pathSetThrough`, `LoanFar`, `loanOf`, `loanThrough` | near and far loans: a set's loans made all far or all near, or both where it is not known which, or read through a reference; a loan's id from a set's entry; whether a loan borrows through its root |
| | `pathSetRemake`, `pathSetSlots`, `pathSetUntagged`, `pwSlotStep`, `pwPlaceSlots`, `pwStoreTagged`, `pwCallMoves`, `pwUntagHolder`, `loanTag` | slots: a set's entries remade; the loans of some slots; tags dropped; a field of a struct declaring lifetimes as a place's first step; what a read or a borrow of it carries; a store's tag; a call that may move borrows between slots, after which a holder's tags are dropped |
| | `pwPlaceOutlives`, `pwStoreEscapes` | whether a place stored into may outlive the function; the store refused when it may and the value carries a local loan, or when it is rooted at a global and the value carries a caller loan |
| | `pwStaticOnly`, `pwStoreStatic`, `pwReachesPtr` | a place whose type holds only `'static` borrows given a value carrying a loan that is not global, refused and the loans dropped; a store's field and struct named; a type reaching a raw pointer, not asked whole |
| | `pwViewLoans`, `pwUniReferents`, `loanMakeView` | a call's result viewing through a reference variable lent to it: a loan of `*r` beside the `&r` loan, marked for the shape check |
| | `pwNamedSig`, `pwArgCarries`, `pwArgCarriesTo`, `pwCallerLoans`, `pwStoreApart`, `pwStaticArgs`, `pwBoundHolds` | named lifetimes: the callee's signature where it names them; what of each argument a result or a store through a writable one may carry, only a global's loans into a value holding only `'static` borrows; a parameter's caller loans, part by part; a caller loan stored apart from its lifetime; a `'static` parameter's argument, or one a `'static` bound governs; what a bounded virtual reference holds, returned or stored |
| | `pwNoteReach`, `pwTieWarn`, `pwTieSpell`, `pwTieMethodBound`, `pwTieBlind`, `pwTiedCallee`, `loanViaVar`, `loanTiedBy`, `loanTiedAt`, `loanTieNote`, `flowOwnDir` | the tie warning: which parameters' caller loans reach a return or a store; the parameter warned of and the signature spelled that separates it; the walks it is silent for; and the loan marked for a caller's refusal to name the signature |
| | `pwStmts`, `pwBlock`, `pwBlockExits`, `pwLoop`, `pwIf`, `pwGuardArm`, `pwJump`, `pwScopeEnd`, `pwScopeEndHanding`, `pwHolderDies`, `pwExit` | forks and joins, loops to a fixed point, jumps, a scope's end as an access (with a block's value in flight), a finalizing holder's death as a use, and an exit's record for the drop-flag client (`pwGuardArm`: a match guard's binding the arm uses again, used where the guard ends) |
| | `pwDropUse` | a use of a place's root variable, checked by the drop-flag client |
| | `pwSeam`, `pwSeamVar`, `pwSeamNote`, `pathSeamLive`, `pwGlobalOnly`, `pwIsGuard` | a seam ("A seam"): what is awaited, the loans in flight across it, and each variable in scope -- its borrows ended, its live mark set, what it would do noted on the `AwaitNode` |
| | `pwYield`, `pwYieldVar`, `pwYieldNote`, `pwGenKept`, `pwYieldCaller`, `pwGenFrameJudge` | a generator's seam ("A yield"): the result handed out, held from there by the stand-in for the generator's caller, and each variable in scope -- the borrows of its own ground that end, its live mark, what it does there noted on the `YieldNode`; at the walk's end, what the frame would keep judged for traced references |
| | `pwOrder`, `pwSeams` | in a function holding an `await`, an operand list in the order generation makes it, a plain path before a seam made after it (`awaitOrder`) |
| | `pwPreBegin`, `pwPreHas` | the arguments of the indexes of places holding a seam in an index (`awaitChainLevels`) walked first, those indexes noted so the walk of each place leaves them out |
| | `pwGpuOneValue`, `pwIsLitIndex`, `pathGpuChoices`, `pwRetFirst` | GPU targets: an `if`'s or a block's value, and a function's returns, against each other (`pathJoin` compares a holder's paths); a literal index |
| `ir/flowdrop.c` | `dropMove`, `dropUse`, `dropRefuse` | a marked move's new state; a use some path left without its value, refused once |
| | `dropStore`, `dropPartStore`, `dropExit` | what each variable a release releases may hold there, gathered over every walk |
| | `dropWalkEnd`, `dropApplyExit`, `dropApplyStore`, `dropApplyPart`, `dropPrint` | a flag for each variable whose state differs at a release; each exit's list rebuilt, each store marked; the `-V 2` tally |
| `ir/flowloan.c` | `loanMake`, `loanCaller`, `loanHeldBy` | a borrow's loan, a parameter's caller loan, and who may hold it |
| | `loanIsLocal`, `loanLocalIn`, `loanMayPointOut`, `loanMayBePointee`, `loanEscape` | a loan of the function's own storage; whether a reference may point beyond the function; an escape reported (`ErrorEscape`, `ErrorCallEscape`) |
| | `loanCallerApart`, `loanStoredApart`, `loanNotGlobalIn`, `loanOfGlobal`, `loanApart`, `loanNotGlobal`, `loanNotGlobalStatic` | lifetimes, named or elided (one path): a caller loan whose part flows to no lifetime where it goes; a loan that is not global, or one rooted at a global; and their reports, a `'static` field's among them |
| | `loanWhole` | a loan of the whole of its root, where a slot's tag stays the root's |
| | `loanAccess`, `loanUse` | a conflicting access records a pending conflict on each holder of the loan; a use of the holder fires it (`ErrorFrozen`, or `ErrorGpuRefChoice` for a `PendingChosen` one; a `PendingSeamLive` one records the variable live after its seam) |
| | `loanIsGlobal`, `loanSeamEnds`, `loanSeamPending`, `loanSeamLive`, `loanSeamFlight`, `loanSeamOf` | a seam: whether a loan is global; the loan a holder holds that ends there, the borrow it was given where that can be told; the pending conflict and the live mark; what is in flight across it; what an ended borrow was of, for the message |
| | `loanLockLive`, `loanLockStillLive`, `loanSetRootedAt`, `loanFlightRootedAt` | a lock's guard given back at its borrow's last use: the live mark of a point (`PendingLockLive`) and whether a use fired it; whether a loan set, or an operand in flight, holds a loan of the guard |
| | `loanIsGenOwn`, `loanGenOwnIn`, `loanYieldPending` | a generator's seam: whether a loan is of the generator's own ground (a local, or its parameters held by value); the first such in a set; the pending conflict of the seam ending it |
| `ir/flowpath.c` | `pwCandidate`, `pwCandApply`, `pathCandFail`, `pathCandFailAccess`, `flowPathWalkOnce` | walk a counted read marked a candidate for its last use as the move it would be; make the survivors moves; fail the one that moved a variable a later read meets, or one a live borrow conflicts with; the walk made again while one fails |
| `ir/flowpath.c` | `pwLockPoint`, `pwLockApply`, `pwLockPos` | the points where a guard might give its lock back, a mark on each holder of its borrow; the points never fired made statements (`flowLockGive`, a `DropFlagNode` flagged `FlagLockGive`) |
| `ir/exp/yield.c` | `yieldGenNew`, `yieldGenOf`, `yieldSplitRegister`, `yieldTypeCheck` | the generators made, each with its `next`, its struct and its seams, numbered once the function is walked; a `yield` type checked against what `next` gives |
| `ir/exp/await.c` | `awaitIsPath`, `awaitReReached`, `awaitOrder`, `awaitChainLevels`, `awaitLeftCallMsg` | where a seam cuts inside a statement ("A seam"): what is a plain path, reached again after the seam; which operands that makes after the last one holding a seam; the refusal of what a call made |
| | `awaitSplitOrReport`, `awaitReportUnbuilt` | the seams of a function flow accepted: a behaviour's split where each awaits a behaviour returning a value, or under `--await-direct` (numbered, each lock's guard marked `VarSeamHeld`, the function recorded for generation, `awaitSplitOf`), unless one stands where the split is not built (`awaitWalk`, `awaitReportIn`); otherwise each reported not built with what it would end, give back, carry (in the order it would die) and leave |
| | `loanNearApart`, `loanChosen`, `loanChosenPending`, `loanIndexedRefs`, `loanOrigin`, `loanMemory` | GPU targets: whether two paths' values point at different places; a choice reported at once, or pending on a holder; a run-time index of references refused; where each choice points, for the message |
| `ir/stmt/module.c` | `modInitOf`, `modInitFlowBegin`, `modInitFlowEnd` | round a module's `init` only: its module's globals without a value start the pass uninitialized, as locals, so `init` assigns each once and reads none first; one never assigned is `ErrorGlobalUninit`. [module](../nodes/module.md), "Init and final" |
| `ir/shapeinfer.c` | `shapeChanging`, `siSettle`, `siInferStruct`, `siMethod` | whether a type changes shape: declared, or found from its methods (a writable `self` method that writes storage, one that returns a borrow); the answer cached on `StructNode.shapeinf` |
| | `siParamWrites`, `siCall`, `siWriteHits`, `siReadsStorage`, `siRooted`, `siHoldsStorage`, `siVisible` | whether a function's body writes storage through one of its parameters: its own assignments, what it lends writable to its callees (asked in turn), storage handed to code it cannot read; memoised, a recursion guessed no |
| | `siAsk`, `shapeParamReshapes`, `shapeTypeReshapes`, `siCallType`, `siTypeWriteHits`, `shapeDemandCallees`, `shapeUnsettled` | the same engine in its other modes (`SiMode`): any field of a parameter's pointee written (a method reshapes); a value of a collection type that is no local replaced, a header field written, or reshaped by a callee, through a parameter or only through a global (a call reshapes). Memoised by function, parameter, mode and type; callees never asked for are checked first; a body not checked yet answers not yet |
| | `shapeKeepsVia`, `shapeKeepFnRef`, `shapeKeepDeferred`, `shapeKeepingCall`, `shapeKeepRecordable`, `skMethod`, `skReached`, `skCollect`, `skHeld`, `siHeldWalk` | `+ ShapeKeeping` on a virtual reference: where a closure, struct or plain function becomes one, each method the trait dispatches to is asked (`SiModeType`) of every shape-changing type its parameters, and for a closure what it borrows, reach through a reference that writes by a shared path (`skWritingHop`: not `uni`, not read-only; the receiver's own state is its own); one that reshapes one is `ErrorNotShapeKeeping` naming the call or store (`siHitNode`). A body not checked yet, or a type whose shape is not settled, accepts and asks again at the end of type check (`conec.c`); each type it reaches is settled with its methods demanded (checked on the spot if not yet, as a `self: &` method copied into an enum's variants is, which no call reaches), so the answer does not depend on the order bodies are checked in; the answer for a pair is kept |
| `ir/reshape.c` | `reshapeCall`, `reshapeReach`, `reshapeReachMode`, `reshapeUniqueLocal`, `reshapeStoreHits`, `reshapeIsSum` | could this call reshape a value of a collection type or an enum: its receiver, its other arguments by what their types reach, a global; could this store; a read-only reference followed only to the `mut` references it holds, a local the function owns whole excused ([A change through another name](#a-change-through-another-name)) |
| `ir/flowpath.c` | `pwShapeBorrow`, `pwShapeCall`, `pwShapeStore`, `pwNarrowShared`, `pwNarrowName`, `Place.narrow`, `Place.shwrite`, `flowWalkFinal`, `flowShapeRetry` | mark a borrow into a shape-changing value, or a reference narrowed into an enum's variant, through a path others may write by; ask every call and store made while it is held; a verdict that waits for an unchecked body |
| `ir/flowloan.c` | `loanShapeMark`, `loanShapePend`, `loanShapeNow`, `loanShapeInFlight`, `loanShapeSamePlace`, `loanShapeFrozen`, `loanExcludesWriters` | the marked loans, the pending conflict (`PendingShape`) or immediate report (`ErrorShapeReshape`, `ErrorShapeStore`, `ErrorVariantReshape`) of a call or store that could reshape one |
| | `Loan.uniq`, `loanAliasMet`, `loanAliasLets`, `loanShapeLazy`, `loanShapePromote`, `loanInnerChange`, `LoanReach`, `loanShapeReaches`, `loanFlightOwnRo` | a `mut` borrow of a `uni` place as an alias loan: the other name for its source that marks the lazy loans, the accesses it lets through, a change to a collection held inside the container, what a call can reach of the locals, a read-only operand beside a `mut` one |
| | `shapeWalkReady`, `shapeWalkDefer`, `shapeWalkDeferred`, `shapeDeclared`, `shapeDeclaredCheck`, `shapeRecordable` | a gated function's walk waits for the types it asks about (`fnDclTypeCheck`) and is made at the end of type check (`doAnalysis`) if a body is not checked yet; the types declaring `ShapeChanging` checked against the methods (`ErrorShapeMark`); the include file's record (`incRecordShape`) |
| `ir/flow.c` | `flowLoadValue` | the walk's spine — tag dispatch for a value being read |
| | `flowLoadThroughRef` | `MayRead` on the reference a value is read through; called from `derefFlow`, `fnCallArrIndexFlow` and `fnCallFldAccessFlow` |
| | `flowNewSelf`, `flowNewSelfThrough`, `flowNewSelfFill`, `flowNewSelfReturn` | an init's `self: &new`: the variable, a use through it, the store that fills it, a return before it is filled ("An init's self") |
| | `flowHandleMoveOrCopy` | move vs. alias, for a value going to a new holder; a tuple literal's element by element |
| | `flowHandleMoveOrCopyLast`, `flowIsCandidate` | `flowHandleMoveOrCopy` for a value going to one new holder, also marking the counted read of a whole local or parameter a candidate for its last use (`RefCountNode.cand`); the path walk decides it ("Candidates for a last use") |
| | `flowHandleMove` | deactivate the source — each move-typed element's, for a tuple literal; for a block or an `if`, what any value it hands back moves out of, marking each move (`FlagMoveOut`, `FlagHollowOut`) and gating the drops where not every value does; hollow a local sole owner moved out through; refuse a move out of a field (`flowRefuseMoveField`) or a global, or out through a borrowed or a shared owning reference or, outside an `@intrinsic` body, a raw pointer (`flowRefuseMoveThrough`) |
| | `flowOwningLocal`, `flowNewHollow` | the local owning reference a move reaches through; the `HollowNode` releasing a hollowed variable as it stands |
| | `flowResultMove` | the same refusals for a returned value, deactivating nothing |
| | `flowIsLvalRead`, `flowIsKeptRead` | the temporary-vs-lvalue test that makes counting correct; the second adds an assignment, whose target keeps its value |
| | `flowTempRead`, `flowIsTemp`, `flowCastHandsOn` | wrap a temporary whose death does something in a `TempNode`, where it is read or thrown away ("Temporaries") |
| | `flowTempHollow` | a move out through a temporary sole owner, noted in its `moved` |
| | `flowInjectRefCountAmt` | wrap a counted reference, or a struct, enum, tuple or array whose death releases one, in a `RefCountNode` |
| | `flowIsRcRef`, `flowIsOwningType` | is this type counted; is it an owning reference, or a tuple of them, that a store releases |
| | `flowHeldCounted`, `flowVariantHeldCounted` | does a copy of this struct, enum, tuple or array add a holder to a counted reference its death releases |
| | `flowMatchBound`, `flowMatchInPlace` | the matched value a match's binding stands for, or NULL; whether the binding is by value, naming the matched value's own storage |
| | `flowScopePush`, `flowScopePop`, `flowAddVar` | the variable stack |
| | `flowLendNote`, `flowLendWritable` | a borrow of a variable's own storage, or a raw pointer made of one, noted on it for generation's lending (`VarFlowLend`); whether a borrow's permission may write |
| | `flowScopeDealias`, `flowVarRelease`, `flowScopeHandsBack` | build a scope's release list; skip an uninitialized, moved-out or handed-back variable; release a hollowed one hollow; one variable's release, whole or hollow, in a `DropFlagNode` where asked; whether a scope hands one of its variables back whole |
| | `flowVarSetFlags`, `flowVarLogMark`, `flowVarPathTake`, `flowVarRollback`, `flowVarJoin` | the main walk's variable flags, logged so that an `if`'s arms are walked from one state and joined |
| | `flowLoopBegin`, `flowLoopJump`, `flowLoopEnd` | a frame for each loop being walked: what each `break` and `continue` to it wrote; where the loop ends, the head's state (entry, continues, body's end) joined, then the breaks over it (§3, "What ends a path") |
| | `flowDropTracked`, `flowDropTrackUninit`, `flowDropNote`, `flowDropOwner`, `flowLvalRootVar` | the drop gate: a tracked variable (any local declared without a value included) changed deeper than its declaration; the variable owning a binding's value; the local a store's target is part of |
| | `flowStateInit`, `flowGateResultAsk`, `flowGateCallAsk`, `flowGateOperandAsk`, `flowGateIsOwnedLent`, `flowGateBoxedAsk`, `flowGateStaticAsk`, `flowGateUse`, `flowGateCount`, `flowGatePrint` | the gate (§3, "The gate"): the questions its triggers ask out of line, the waiting operands' borrows, written or an owner's implicit lend, the `-V 2` tallies |
| `ir/flowgate.h` | `flowGateHolder`, `flowGateAssigned`, `flowGateResult`, `flowGateCall`, `flowGateOperandNext`, `flowGateOperand` | the gate's triggers as inline tests, dismissing what cannot carry a borrow without a call |
| `ir/itype.c` | `itypeCarriesBorrow`, `itypeCarriesEndingBorrow` | may a value of this type hold a borrowed reference; one of a lifetime that ends, not `'static`; a struct's answers remembered in `StructNode.carriesborrow` and `carriesending` |
| | `itypeDropReadsBorrow`, `itypeHoldsBorrowOf`, `itypeWritableBorrowDepth` | may a value's death read a borrow it holds (the drop check, and whether an `alloc` is a store; a type it cannot see all of, such as a type parameter, an open trait, an opaque struct, a closure or a walk past 16 nested structs, answers yes); can a borrow of a given type be stored in a value of this type; how many writable borrows deep a store into one can reach. The walk stops at 16 nested structs and answers the depth it was asked, so it first asks whether a struct can hold a writable borrow at all (`StructNode.carrieswritable`), and answers 0 for one that cannot, however deep it nests |
| `ir/exp/block.c` | `blockFlow`, `blockResultMove`, `blockResultCount` | scope push/pop, `blockret` injection, result walk then dealias capture; a `return`'s move source, a returned block's or `if`'s values moved; a counted copy handed out of the scope counted, unless a variable of it handed back whole (`flowScopeHandsBack`); a loop body one level deeper, with its frame (`flowLoopBegin`, `flowLoopEnd`); a `break` or `continue` handing its state to its loop (`flowLoopJump`); whether every path jumped away (`jumped`) |
| | `blockDiscards` | a block throwing its final expression's value away |
| `ir/exp/if.c` | `ifFlow` | each arm from the state its conditions leave, the arms that did not jump away joined; later conditions and arms one level deeper |
| `ir/exp/assign.c` | `assignlvalrtype`, `assignSingleFlow`, `assignBorrowLifetimeCheck`, `assignIsLocalPlace` | `MayWrite`, `VarInitialized`/`VarMoved`/`VarHollow`, `FlagFirstAssign`, the `HollowNode` round a hollowed variable's new value, borrow lifetime of a store into a global or through a reference (one into a variable's own storage is the loan walk's) |
| `ir/stmt/swap.c` | `swapFlow` | `MayWrite` on both sides; borrow lifetime once in each direction |
| `ir/exp/nameuse.c` | `nameuseFlow`, `nameuseFlowBorrowed` | the only place the flags are *diagnosed* on, a hollowed variable as a moved one; both `ErrorMove` messages, and for a borrowed variable only the moved-out one |
| `ir/exp/borrow.c` | `borrowFlow`, `borrowFlowPlace` | the borrowed place must not be moved out: the variable at its root goes to `nameuseFlowBorrowed`, which refuses it moved out or hollowed but not uninitialized; a reference it is reached through is loaded as a value and not read through, an index is read; a temporary at its root wrapped; no aliasing tracked, but the borrow noted on the variable at its root (`flowLendNote`) |
| `ir/stmt/return.c` | `returnFlowEscape` | `ErrorEscape` for a returned borrow of a local |
| `ir/exp/arraylit.c` | `arrayLitFlow` | each element of the list form a holder; the fill form's one constant read |
| `ir/types/reference.c` | `refAdoptInfections` | where a reference type acquires `MoveType` |
| `ir/types/region.c` | `regionIsCounted`, `regionIsOwning`, `regionMethod` | which region methods a region declares, which is what flow asks of it |
| `genllvm/genlalloc.c` | `genlRegionAlias`, `genlReleaseOwning`, `genlHollowRelease`, `genlDealiasNodes`, `genlTempKeep`, `genlTempsEnd`, `genlTempsJump` | what consumes everything flow injected |
| | `genlDropFlagBegin`, `genlDropFlagSet`, `genlDropFlagIf`, `genlDropFlagUse` | a variable's drop flag: made, updated where its value arrives or leaves, tested round a release |

Test sources that pin behavior precisely: `test/cases/move/move-flow-*.cone`,
`test/cases/region/region_flow*.cone`, `test/cases/ref/ref_flow.cone`,
`test/cases/ref/ref_flow_return.cone`, `test/cases/core/core_flow_gate.cone`, and
for the loan walk `test/cases/ref/ref_flow_freeze.cone`,
`test/cases/ref/ref_flow_freeze_loop.cone`, `test/cases/ref/ref_freeze_success.cone`, for an owner's
implicit lends to one call with no written borrow to gate the function
`test/cases/ref/ref_flow_ownerlend_call.cone` and
`test/cases/trait/trait_flow_vref_owner_call.cone`, and for a borrow a call
returns `test/cases/collection/collection_flow_freeze.cone`,
`test/cases/region/region_flow_arena_freeze.cone` and
`test/cases/collection/collection_freeze_success.cone`, and for a borrow held
inside a value `test/cases/region/region_flow_pool_freeze.cone` and the
`lifetime` group's `lifetime_free_*_holder_*` scenarios, and for drop flags
`test/cases/move/move_drop_flags.cone`, `move_drop_flags_agree.cone`,
`move_flow_paths.cone`, `test/cases/region/region_drop_flags.cone` and
`test/cases/struct/struct_final_reassign.cone`, and for temporaries
`test/cases/struct/struct_final_temporary.cone`, and for a seam the
`concurrency` group's `concurrency_await_*` scenarios.

## 11. What lives elsewhere

| Question | Note |
| --- | --- |
| What the three reference axes mean, and what each permits | [References and Regions](../../../../doc/design/references-and-regions.md) |
| Which safety properties actually hold today | [Safety](../../../../doc/design/safety.md) |
| When a function is type checked at all | [Type Check Phase](type-check.md) |
| What a borrow's type records, and where | [Type Check Reasoning](type-check-reasoning.md), "Borrows: where type check stops" |
| How the allocation header is laid out | [Generation](generation.md), "The allocation header" |
