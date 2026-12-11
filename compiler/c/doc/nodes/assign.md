`AssignNode` is where most of Cone's mutability and ownership enforcement
actually lands — not in type check, but in **flow**. Assignment is also an
expression: its value is the rval's.

**At a glance.** Built by `parseAssign`. Name resolution walks both sides. Type
check dispatches on whether each side is a tuple — a two-by-two, hence four
helpers — and coerces. Flow does the real work: write permission, initialization
tracking, move-or-copy, borrow lifetime, and the `FlagFirstAssign` marker
generation depends on. Generation stores, releasing the previous value first.

*Provenance: read from source; the tuple-return defect in Flow was measured
against emitted LLVM IR.*

## Principles — [derived]

⚠ **Read from the code and this note's own prose, not confirmed by the author.**
Each was already stated here as description; promoting it to a principle asserts
it is a ruling position rather than an incidental fact, and that assertion is
what has not been checked.

**Mutability and ownership are enforced in flow, not type check.** Type check
decides whether the types fit. Flow decides whether the write is permitted,
whether the value moves or copies, and whether a borrow outlives what it points
at. ▸ **So a new ownership or permission rule is added in `flow.c`, and a
type-check helper that starts reasoning about permissions is in the wrong file.**

**Assignment is an expression, and its value is the rval's** — not the lval's,
and not nothing. ▸ **That is what makes `a = b = c` mean what it looks like, and
why `vtype` comes from the right-hand side.** `:=` exists because the other
answer — yielding the target's prior content — is occasionally wanted, and it is
a separate operator rather than a mode on this one.

**Operator-assignment is desugared, never a node.** `+=` becomes an `FnCallNode`
carrying `FlagOpAssgn`, lowered to the base operator's method. ▸ **So a new
op-assign form costs a parse entry and nothing else — no IR node, no phase arms,
no generation case.** A second assignment-shaped node would have to re-implement
every rule above, and would drift from them.

**Assignment binds loosest and recurses rather than loops.** ▸ **Right-
associativity falls out of the recursion.** A loop here would silently make it
left-associative.
⚠ **The weakest of the four, and it may not be a principle at all** — the note
describes a mechanism and its consequence, and whether right-associativity was
chosen or fell out of recursive descent is not recoverable from the code.

## Shape

| Field | Meaning |
| --- | --- |
| `lval` | assignment target |
| `rval` | value assigned |
| `assignType` | `NormalAssign` or `LeftAssign` |
| `vtype` | **the rval's type** — an assignment is usable as an expression |

`LeftAssign` (`:=`) differs only at generation, where the node's value is the
target's content *before* the store rather than after.

Operator-assignment (`+=`) is **not** this node. `parseOpEq` builds an
`FnCallNode` with `FlagOpAssgn`; `fnCallOpAssgn` and `fnCallOpEqMethod` lower it
to the base operator's method, `{let tmp = &mut x; *tmp = *tmp + e}`. An `e`
holding an `await` is made first, into a local of the rewrite, so that the
place is borrowed, read and written after the seam
([Flow](../phases/flow.md), "A seam"). `<->` is a `SwapNode`, its own thing.

The rewrite keeps what `x = x + e` does with one reach of `x`:

- The block carries `FlagOpAssgnBlk`. Its value is what the store left in the
  place, so of a move type it is no temporary: `flowIsTemp` answers no, and no
  statement's end finalizes it under the place.
- A receiver that is a reference which moves (a sole owner, a `&uni`) is not
  taken into `tmp`: `borrowOpAssgnReferent` rewrites it to `&mut *x`, and what
  changes is what it refers to.
- The result is coerced to the place's type, or is `ErrorInvType`.
- A `+` that takes `self` by value, of a move type, on a local that may be
  written is written as `x = x.+(e)`, with no `tmp`. Any other place keeps
  `tmp`, and flow refuses the move out through it (`ErrorMoveOut`).

## Parse

`parseAssign` is the loosest binding level and does **not** loop — it recurses
into `parseAnyExpr` for the right-hand side, so assignment is
**right-associative**. It handles `=`, `:=`, `<->` and every op-assign form. A
declaration of several names is built by `parseDestructDcl`, which `parseExprBlock`
calls where a `let` or `var` declaration is followed by a comma.

## Several targets, `_`, and a declaration of several names

Each target takes **exactly one value**, and one target takes **the whole of what
it is given**. `a, b = f()` and `a, b = x, y` need as many targets as values
(`ErrorTargetCount`, whichever way the count is off); `x = a, b, c` stores the
tuple whole where `x` is a tuple of that type, and is `ErrorOneTarget` otherwise.
A target for a value the code does not want is `_`: it is the whole of the
statement's way to say "evaluate this and drop it".

**`_` is a target, never a variable.** It is a `NameUse` of `anonName` that name
resolution leaves unbound (`assignTargetNameRes`), so it has no declaration:
`assignIsAnon` is the one test for it, and every phase that walks a target asks it
before reaching for the declaration. Its type is the type of the value it takes
(`assignAnonTypes`). Flow treats it as any target for the value: the value is
moved or counted (`flowHandleMoveOrCopy`) and nothing about a variable changes
(`assignlvalrtype` returns early). The temporaries its value's expression made
(a borrow `&T()` lent to the call), and the value, die at the statement's end
as a bare expression statement's do. Generation drops the value at the statement's
end: `genlStore` hands it to `genlDiscard`, which keeps it in a temporary's slot
(`genlTempKeep`) so it is finalized with the statement's other temporaries, newest
first: the value is the newest, so it dies before the temporaries it borrowed
(pinned by `test/cases/move/move_discard_order.cone`). `_ = f();` is one target taking the whole value, a tuple included. `let _ =
f();` is the same statement (`parseExprBlock` builds an assignment, no
declaration).

**`let a, b = values;` is a declaration written as two things.** `parseDestructDcl`
adds a `VarDclNode` for each name that is not `_`, with no value and
`FlagDestructDcl`, and then one `AssignNode` flagged `FlagDestructAssign` whose
lval is a tuple of uses of those names (bound to their declarations from the
start) and `_`. Three things are different from a name declared with its value:

- *Name resolution.* The assignment resolves its values first, and only then hooks
  the names (`varDclHook`); `varDclNameRes` hooks nothing for a flagged name. So
  `let u, v = v, u` means the outer `u` and `v`, as `let u = v;` would.
- *Type.* A name with no declared type takes the type of the value it is given
  (`assignDestructInfer`). A list of values is checked value by value, each as the
  initializer of a variable (`varDclTypeCheck` with the value set for the call),
  so a literal takes the type a `let` would give it; one value is checked once and
  its tuple type read. `varDclTypeCheck` leaves a flagged, untyped name alone
  until then. A name with a declared type is checked as any assignment checks it.
- *Count.* The assignment's check refuses a count that is not the targets'.

Flow and generation see an ordinary parallel assignment (`assignParaFlow`,
`assignMultRetFlow`) to variables that hold nothing yet. A `let` name is given its
value once, which is how a `let` local without a value is initialized.

**The values of a declaration of several names are one initializer.** A temporary a
borrow in them is rooted in lives to the block's end, as `let a = &f();` extends it
([vardcl](vardcl.md), "Temporaries an initializer extends"): `let a, b = &f(), &g();`
walks the value tuple's elements as the extending positions of a tuple, in the order
they run. `blockStmtTypeCheck` begins the extension for the flagged assignment, with a
stand-in variable of the names' scope as its owner (so no name's own check begins a
second one), and `assignTypeCheck` walks the checked values once (`varDclExtendInit`).
A borrow that is not in an extending position (`id(&f())`) is `ErrorFrozen`, for a name
declared alone or among several.

## Name resolution

`assignNameRes` resolves `rval` and the places of `lval`; the targets that are
`_` name nothing and are left. A flagged assignment resolves its values first, then
hooks the names it declares.

## Type check

`assignTypeCheck` checks the targets (`assignTargetsTypeCheck`), then dispatches
on whether each side is a `VTupleTag`. **That two-by-two is why there are exactly
four helpers:**

| lval | rval | Helper | Means |
| --- | --- | --- | --- |
| single | single | `assignSingleCheck` | ordinary assignment |
| tuple | tuple | `assignParaCheck` | parallel assignment, element by element; the counts must agree |
| tuple | single | `assignMultRetCheck` | a call returning several values, destructured; the counts must agree |
| single | tuple | `assignToOneCheck` | one target, several values: `ErrorOneTarget` |
| single, of a tuple type | tuple | `assignSingleCheck` | one target, one tuple value |
| `_` | tuple | `assignSingleCheck` | one target taking the whole tuple, dropped |

Then `vtype` becomes the rval's type.

**No value of an `@unsized` enum is assigned.** Its variants differ in size, so
a target holding one (`*r`, `p[1]`) and a value holding one (`*s`) are refused
by the walk of the typed body (`ir/byvalue.c`), for `=`, a multiple assignment
and `<->` alike, as is every other use of such a value
([Type check](../phases/type-check.md), "Size"). A variant given to such a
target does not coerce to it, and `assignSingleCheck` reports that as the same
`ErrorNoSize` rather than as a type mismatch.

**No whole value of an open trait is stored**, for `=`, a multiple assignment
and `<->`, whether the target is reached through a reference or a pointer
(`byValueOpenTrait`, the same walk, `ErrorNoSize`). The store would be a copy of
the trait's whole layout, end padding included, and LLVM may make it a `memcpy`:
an implementation keeps fields of its own in that padding. A store to a field
the trait names is a store of the field alone. A generic instance whose type
argument is the trait is refused in the instance; a trait's default method is
checked in each implementation, where `*self` is the implementation.

**An init's `*self = T(...)` may not run the init it is in.** After an
ordinary single assignment, `assignInitRecurse` asks whether the lval is
`*self` of the function being checked and the rval a construction lowered to
a call of that same function: a declared init is preferred to the implicit
one ([struct](struct.md), "Initializers"), so positional arguments shaped like
the fields select the init itself, and filling self would run it again
(`ErrorInitRecurse`, naming the fields' form, which only the implicit init
takes). It is asked here, not at the construction, because only this form is
refused: the same construction as a child value or an allocation's value is
ordinary recursion.

**One lval of a tuple type takes a value tuple whole.** `p = 5, 6` (the
parentheses in `p = (5, 6)` change nothing) gives a `(i64, i64)` variable both
values, each coerced to its element's type by `vtupleCoerce`, exactly as its
declaration's `var p: (i64, i64) = 5, 6` does. The parser builds the same nodes
as for a list of values given to a variable of another type, so only the lval's
resolved type tells the two apart: `assignOneTakesTuple` asks it. A tuple whose
count differs from the lval's is refused (`ErrorInvType`), and so is `p = (3, 4),
5`. `core_tuple_assign` and `core_typecheck` pin it.

**A list of values given to one target of another type is refused.** `x = a, b,
c` where `x` is not a tuple of that type is `ErrorOneTarget`: a single target
takes the whole of what it is given, and `assignToOneCheck` still type checks the
values so that an ill-typed one reports its own error beside the count's. The
assignment's value is the whole rval tuple, so `assignParaCheck` gives it a type
listing every value as coerced to its target's. `core_success`, `core_typecheck`
and `core_destructure_reject` pin it.

**Type check does not check mutability.** It coerces and it types. Everything
about whether the write is *allowed* is flow's.

**The rval's type is resolved before it is asked whether it is a tuple.** An
alias is transparent and nothing rewrites it away, so a call whose
return type was written as a name for the tuple carries that name as its type.
`assignMultRetCheck` and `assignMultRetFlow` both reach the element list through
`iexpGetTypeDcl`.

## Flow

**What a store gives stays in its target.** A `NormalAssign`, and a block
carrying `FlagOpAssgnBlk`, gives the value the target now holds, so a move type
is not taken from it: `flowMoveSource`, which every taker of a value reaches,
refuses it (`flowGivesStored`, `ErrorMove`), and refuses a move out through it
too. A loop's final expression loops back, so nothing takes it and it is let
through. `:=` gives the value it replaced, which has no other holder.

`assignFlow` mirrors the same two-by-two, and the work is in `assignlvalrtype`,
which every path calls. `assignSingleFlow` first moves or copies the value out
of its source (`flowHandleMoveOrCopy`: a move type deactivates its source, an
lvalue read of a counted reference gets a `+1`), and only then asks about the
target, as generation evaluates the value before it stores over the target: so
`p = p`, or `p = if c {p} else {q}`, finds `p` empty where the value left
it, and releases nothing the new value still is. A parallel assignment
(`assignParaFlow`) takes every value before it stores over any target, as
generation evaluates them all first: `a, b = b, a` swaps two values that move.
Per target:

1. **A `_` changes no variable.** `assignlvalrtype` returns early for it; the
   value is moved or counted like any other and dropped at the statement's end
   (Generation).
2. **Write permission.** `iexpGetLvalInfo` walks the lval to its variable,
   computing the effective permission — through derefs, indexes and field
   accesses, taking the reference's permission where one is crossed. Without
   `MayWrite`, `ErrorNoMut`. The exception is a variable that holds nothing yet,
   which is how a `let` local gets initialized once.
   **A place holding an atomic value** (`itypeHoldsAtomic` of the lval's type:
   an `AtomicValue` struct, or a tuple, array, struct or enum holding one
   inline) is replaced plainly only through a unique path
   (`assignAtomicStoreCheck`, also asked of both sides of a swap): the place
   must be reached through no reference but `uni` and `new` ones
   (`iexpPathNonUniLink` finds the first that is not), else
   `ErrorAtomicPlainWrite`. A variable, a field of a value held by value and a
   raw pointer's target pass. The atomic's own operations are no store and are
   never asked. Reads need no rule: an atomic value moves, so it is never read
   out through a borrow.
3. **Initialization tracking.** Set `VarInitialized`, clear `VarMoved` and
   `VarHollow` (`flowVarSetFlags`), and note a tracked variable stored over
   deeper than it was declared, which sends the function's drops to the path
   walk (`flowDropNote`). A store into a field or an element of a local never
   given a value is `ErrorMove` here ("stored only into a variable that holds
   a value"), and so is one into a local whose whole value was moved out
   ("not stored into a variable whose value has been moved out"); where only
   some paths gave it a value, or moved it out, the path walk's
   (`dropPartUse`, which alone sees a move in a loop's earlier pass): the whole
   variable is given a value first. A hollowed local is not refused.
4. **`FlagFirstAssign`** on the lval's name-use node when the variable holds
   nothing whole: never initialized, moved out, or hollowed — or is a match's
   binding by reference, a copy of the matched reference, which owns nothing (a
   binding by value is the matched value's own storage, `flowMatchInPlace`, and
   its store releases what it replaces). Generation reads this to *skip* releasing a
   previous value that never existed or that another owner now holds. It is a
   per-site flag, from the state along the walk in source order; where that may
   differ by path, the path walk's drop-flag client sets or clears it from
   every path, or marks the site `FlagDropTest`, so the variable's drop flag
   decides ([Flow Analysis](../phases/flow.md), "Drop flags"). A store over a
   field or an element of a local's own value (`flowLvalRootVar`) is marked
   `FlagPartNoPrior` the same way when the local is hollowed (or is a
   match's binding by reference). A
   hollowed variable's old allocation still has to go back:
   `assignlvalrtype` builds its `HollowNode` and `assignSingleTarget` wraps it
   round the rval, after the rval's own move-or-copy, so the old allocation is
   released once the new value is evaluated, as `genlStore` orders a whole
   release. `assignMultRetFlow` has no one value to wrap, and leaks it.
5. **Borrow lifetime.** When both sides are references and the lval is a borrow,
   `lvalscope < rvaltype->scope` is `ErrorInvType`, "lval outlives the borrowed
   reference you are storing". A slice carries the same scope as a single
   reference, so both tags are subject to it. `lvalscope` comes from
   `iexpGetStoreLvalInfo`: the place's lifetime as a borrow of it would have it
   ([references](references.md)), except that a parameter and its by-value
   parts stay at the caller band its type promises, 1, since what is stored
   there is read back out with its type's lifetime. A place with no variable at
   its root (reached through a call's result or a raw pointer) is the global
   scope, 0: `iexpLvalInfo` writes it for every such root, so a borrowed
   parameter is refused there, the same on every platform (an unwritten scope
   was read as stack garbage until lane 710). So is a place whose path crosses
   a raw-pointer dereference (a `*p`, a field or element of one, or a field
   access through a pointer, whether `p` is a parameter, a local, a field or
   another pointer): `iexpScopeThroughPtr` sets it for a store, since the
   holder is what the pointer points at, not the variable that holds the
   pointer, and a type that names no lifetime is read as global (Jon, 18 Nov
   2026; lane 735). `(*p).r = x` with `p: *Cell` and a borrowed `x` is refused
   as `(*cell()).r = x` was. A borrow of such a place, not a store, keeps the
   scope its path gave it. A reference to a function (`&fn`, not a closure's
   `&<fn`) has no scope at all, `iexpIsFnRef`: what it refers to exists for the
   whole program, so it is global wherever it came from and
   `assignBorrowLifetimeCheck` never refuses storing one (Jon, 19 Nov 2026;
   design principles, section 7; lane 749). `swapFlow` applies the same check to
   both sides.

`assignMultRetFlow` runs `assignlvalrtype` per lval, then the same
`flowHandleMoveOrCopy` on the one rval: a destructured call result is a
temporary and counts nothing, while a destructured tuple *variable* gets one
`RefCountNode` over the whole tuple whose `counts` array carries a `+1` per Rc
element — see [Flow Analysis](../phases/flow.md), "Moves and counting". An
element a `_` takes is counted like the rest, and the drop at the statement's
end takes the count back. On the return side, `flowScopeDealias` walks a `VTupleTag` return element by element
and exempts each from release, so the callee does not free what it is handing
back.

## Generation

`genlExpr`'s `AssignTag` case handles `LeftAssign` (evaluate the target's
content first, that is the node's value) and tuple destructuring on the target
side via `extractvalue`, then `genlStore`. One target is given the whole value.

`genlStore` **drops the value a `_` takes at the statement's end** (`genlDiscard`:
a temporary's slot, finalized with the statement's other temporaries), and
otherwise releases the lval's previous value before overwriting, after the new value is
evaluated: an owning reference through the `genlReleaseOwning` scope exit uses
— a `Uni` reference or slice is freed, an `Rc` one drops a holder, a tuple's
owning elements each — and anything else with a death in place
(`genlFinalizeAt`), unless `FlagFirstAssign` (a variable) or `FlagPartNoPrior`
(a part of a local's own value) is present, and under `FlagDropTest` only when
the variable's drop flag says the value is there. The lval need not be a
variable: a field, an element, or a dereference releases what it held just the
same, through a raw pointer too: `*p = v` treats the slot as holding a live
value, and `mem.writeRaw` is the write for memory that holds none (ruled 1 Nov). A flagged variable stored over whole has its
flag set after the store.

## Hazards

- **Mutability is enforced in flow, not type check.** Looking for `ErrorNoMut`
  in `*TypeCheck` will not find it.
- **A function that fails its flow gate gets no mutability checking at all**,
  and no `FlagFirstAssign` — so generation then releases uninitialized storage
  on first assignment. Safe only because generation does not run when errors
  were reported.
- **`+=` is not an `AssignNode`.** It is an `FnCallNode`. Code matching on
  `AssignTag` to find "all writes" misses every op-assign and every swap.
- **`iexpGetLvalInfo` and `iexpIsLval` are different questions.** The first
  computes permission and scope; the second only answers whether something can
  be a target. Flow uses a third, `flowIsLvalRead`.
- **Assignment is right-associative** — `a = b = c` is `a = (b = c)`, and works
  because assignment is an expression.

## What lives elsewhere

- The four type check helpers and why four: [Type Check Reasoning](../phases/type-check-reasoning.md), "Tuples and multi-value assignment"
- Move-or-copy, and what the count counts: [Flow Analysis](../phases/flow.md), "Moves and counting"
- Where else borrow lifetimes are enforced: [Flow Analysis](../phases/flow.md)
- Operator lowering: [fncall](fncall.md)
