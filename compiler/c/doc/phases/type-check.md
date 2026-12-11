Type check has two halves. **This note covers *when* a declaration is checked**:
what demand means, the two marks a declaration carries, what a declaration still
under check can answer about its type and its size, and the order each
declaration kind resolves in.
[Type Check Reasoning](type-check-reasoning.md) covers *what* the checks decide.

Read this when a declaration is analyzed in an order you did not expect, when a
type reports no size, when something is called circular, or before changing
anything that walks declarations.

*Provenance: measured. Every claim here was produced by running the compiler
rather than reading it — see [Measuring](../diagnostics/measuring.md).*

## 1. Where this phase sits

```
parse  ->  name resolution  ->  type check  ->  generation
                                    |
                                    +--> flow analysis, per function
```

**Name resolution is one eager pass over the whole program**, with a global gate:
if it reports anything, `conec.c` returns before type check begins. So type check
never meets an unbound name and nothing has to reason about a partly-bound
declaration. The exception is a pattern's bare root, whose meaning depends on the
matched value's type: the `is` test and the conversion that hold it bind it
first (`castPatternBind`, see [cast](../nodes/cast.md)), so nothing else meets it
unbound either.

It stays a source-order pass deliberately, with one use of demand. Binding a
name needs the declaration to *exist*, not to be analyzed, and the parser
guarantees that — so a name never needs demand. What does is a type's
dictionary: the members it inherits are copies of a trait's, so the trait must
be complete first, and `structNameRes` resolves it when it is first needed.
That is affordable only because it is confined to a type reached from a type:
**name resolution binds through a global slot**, and jumping out of a function
body into an unrelated declaration would leave that function's locals still
plugged in, so a matching name in the declaration jumped to would bind to one
of them. A type reached from a type has only module names and the demanding
type's generic parameters plugged in, and the target's own scope is hooked over
them, or in place of them where it is another module's. Demand from anywhere else would mean saving and restoring the whole hook
stack at every jump. The mechanism is [Name Resolution](name-resolution.md)
section 3.

**Type check has no such constraint**, so it can be suspended anywhere and
re-entered with nothing to save. The one place it hooks at all is generic
substitution — `clonePushState` hooks the arguments, `cloneNode` reads them,
`clonePopState` unhooks — and that is self-contained within one instantiation,
which is not a suspension point.

**What the eager pass costs** is the global gate: one unresolved name anywhere
stops the compile before any type checking, so a file cannot report a name error
and an unrelated type error in one run. Removing it needs a per-node
unresolved/resolving/resolved state, and every site that reads `dclnode`
handling an unbound one.

**Type check is demand-driven and it interleaves.** A declaration reaches names
belonging to other declarations, so its type check suspends, the named
declaration is analyzed, and only then does the first resume — and that nests. At
any moment several declarations are part-way through their own type check at
different depths, which is what puts the work in dependency order rather than
source order.

**Flow analysis is terminal and per function.** It runs at the close of a
function's own type check, on that function's body, and nothing ever demands a
flow result from elsewhere.

**Lowering belongs to type check**, all of it. Lowering is what establishes a
node's type — `fnCallLowerMethod` sets a call's `vtype` from the method it
selects, and the parent expression needs that type — so it can be neither earlier
than types nor later.

## 2. Principles — the rules

⚠ **Measured, not read** — every claim in this note was produced by running the
compiler. **Unchecked with the author is the claim that these are ruling
positions rather than the present arrangement.**

▸ **What the eight collectively forbid is any dependence on source order.**
Reaching a name pulls its declaration forward, so the order declarations appear
in decides *when* each is analyzed and never *whether*. A rule that only holds
when declarations are written in a particular sequence contradicts the set.

1. **Reaching a name analyzes its declaration** before continuing.
2. **A finished declaration answers from what it recorded.** — `TypeChecked`
3. **A declaration establishes its own type before analyzing anything that could
   refer back to it.** — `TypeChecking`
4. **A field asks its type for a size.** A type still being laid out has none,
   and the field that asked reports it. — `TypeChecked` means *laid out*
5. **"No known size" names its cause and the chain that led there.**
6. **A constant or inferred declaration re-entered before its type exists is
   circular**, and says so.
7. **Instantiation depth is bounded by a limit**, checked where instances are
   created.
8. **Entering a declaration saves and resets the walk context.**

## 3. The two marks

Every declaration carries two bits in its node `flags`:

| Flag | Value | Means |
| --- | --- | --- |
| `TypeChecking` | `0x4000` | Type check of this declaration has begun and not finished |
| `TypeChecked` | `0x8000` | Type check of this declaration finished |

**They are type check's marks, and only type check's.** `inodeTypeCheck` sets and
tests them, in two branches: one for type nodes and modules, one for every other
declaration (`inodeIsDcl`). `inodeNameRes` neither sets nor reads them — it is a
bare dispatch with no guard — and neither does flow analysis. `TypeChecking` means
*this declaration's type check has begun*, not that anything about name
resolution is in progress.

That is safe rather than an oversight, and the global gate is what makes it so:
name resolution finishes over the whole program before type check starts, so
every declaration is fully bound before any mark is set. There is no cross-phase
state to keep consistent because there is no overlap. Name resolution keeps two
marks of its own for the one place it leaves walk order — `NameResolving` and
`NameResolved`, on a module and a struct only, distinct bits that type check
never reads — so were the two walks ever merged (section 1), the four would
still not meet.

`TypeChecked` returns at once — type check lowers and replaces nodes, so a second
walk of a declaration corrupts it, which makes the mark a correctness requirement
rather than an optimization.

**Read `TypeChecked` as "this declaration was type checked", never as "the node
carrying it is a type".** Most things carrying the mark *are* types, which is
what makes the reading tempting and wrong. The name states which phase owns the
mark; it says nothing about what the marked node is.

**For a type, `TypeChecked` means laid out**, not "everything about me is done". It
is set in `structTypeCheck` at the point the layout settles — fields indexed,
size known, method set complete — and the type's members are not analyzed by
that check at all: they wait until no layout is in flight anywhere (section 4,
"Layout before members"). So a method may use its own type by value,
`fn twin(self) Self`, or any other type, and find its size settled. Nothing
needs a state stronger than "laid out", and nothing should be added that does —
see "Settled deliberately" below.

**The marks live on the node, not on the name.** Generic and macro instantiation
clones declarations, and each clone is legitimately unanalyzed, so every clone
function clears them. `cloneStructNode`, `cloneFnDclNode`, `cloneVarDclNode` and
`cloneFieldDclNode` all do. **Anything added to a node's `flags` needs its clone
audited** — three separate defects in this codebase have been a clone carrying
state it should have cleared.

## 4. Demand

A name use analyzes the declaration it names, then reads what it needs:

| Site | Reaches |
| --- | --- |
| `nameUseTypeCheckType` | a type declaration |
| `nameUseTypeCheck` | a value declaration — variable, function, field, constant |
| `fnCallTypeCheck` | its callee, arguments and receiver |
| `fnCallLowerMethod` | every candidate a member name declares, before selection compares signatures (`fnCallDemandCandidates`) |
| `fnCallLowerOverloadFn` | every candidate an overload name declares, a type's or a module's, the same way |
| `structCheckTraitReqs` | each method a mixed-in trait requires, before the type's own is compared with it |
| `structMapVtableImpl` | each method of a type that fills a trait's slot, before signatures are compared: a type declared in a later file has not checked its members when an earlier file's method makes it a trait object (Bug 28) |
| `itypeTypeCheck` | any type named in a signature or a declared type |

**A member name is a use too.** A type checks its methods in order, so from
inside one of them a method declared later — or spliced in after the type's own,
as an enum's are into each variant — is not yet analyzed, and an unchecked
signature's reference parameter matches no receiver. `self.later()` was
`ErrorNoCandidate` while the bare `later()`, which reaches it through
`nameUseTypeCheck`, worked. Selection now demands each candidate first, under a
walk state of the candidate's own type rather than the caller's (Rule 8:
`fnDclTypeCheck` compares a method's `self` with `pstate->typenode`). A number
type's methods are skipped: corenumber builds them typed and nothing checks them.
**An overload name is a use too**, and the call through it skips the name-use
check, so its selection demands each candidate the same way; a module's function
is checked with no type around it, as the module's walk checks it. An unchecked
candidate declared later in its module compares its parameters, but its return
type is still the generic call written, `List[Vec2]`, so the call's value fits
nothing that wants the instance.
**A bare name is demanded the same way** (`nameUseTypeCheck`): a member of a type
not yet begun is analyzed under its own type's walk state, not the use's. A bare
call in a generic enum's variant is bound to the enum instance's own method, and
checked under the variant's state that method was refused as not taking the
variant for `self`; it was reached only when a variant's members happened to be
checked before its enum's.

Because the declaration is analyzed at the moment a use has to decide anything
about it, each decision is locally justified. A namespace asked for a member is
complete — the traits taken in by name resolution, or, for an instance of a
generic trait, at step 4 below. A type read for its size has one, or says why
not.

**Source order does not decide what is analyzed, only when.** The driver still
visits every declaration; one already analyzed by demand returns at once. So an
unreferenced declaration with an error still fails the compile, and a function
may name a global declared below it — including one whose type comes from its own
initial value, which is the case nothing else can serve.

**Locals are not part of this.** They are hooked and unhooked during the walk, in
source order, and `var a = a` inside a function fails at name resolution because
the name is not yet in scope.

**A trial does not own what it reaches.** Three checks run on a copy to learn
whether it checks, with the copy's diagnostics counted and thrown away (`ErrorTrial`,
`shared/error.h`): a closure's body under a guess at its permissions
(`closureTry`), the head of `new a[T](...)` (`typeLitNewInRegion`), and a macro's
`lazy` argument against its parameter's type (`macroArgTrial`). The copy's
names are the program's declarations, and demand checks a declaration the first time
anything reaches it, trial included. That declaration is checked once, so what it
reports must not go with the trial: `inodeTypeCheck` opens a loud window
(`errorLoudBegin`) around any declaration with an owner that is first reached while a
trial is open and that the trial did not make (`closureTrialOwns`: a closure's hidden
struct and `()`, an anonymous function, and an instance of a generic made with one,
all made since the outermost trial began, are the trial's). In the window
diagnostics print and are kept when the trial ends; the trial's own verdict counts
the rest. A closure's body uses `errorsOwn`, which leaves the window's out, to tell
its own failure from another declaration's.

**What a trial makes is not generated.** Checking a copy builds what the copy
holds: a closure's hidden struct and its `()`, an anonymous function, a holder
for a plain function, and an instance of a generic made with one of those. They
are the trial's, made to be checked and dropped, so they never reach generation:
a closure, holder or anonymous function built while a trial is open
(`errorSilent`, outside a loud window) does not join the module (`closureBuild`,
`closureFnHolder`, `closureTypeCheck`), and an instance whose type arguments name
one (`closureTrialArgs`) is memoized while the trial runs, so the trial's own
check finds it again, and taken out of its generic's `memonodes` once no trial
is open (`genericTrialPurge`, called as each trial closes). So a closure written
inside another closure's body, or inside a macro's lazy argument, is generated
once, as written.

### Layout before members

**Every type is laid out before any type's members are checked.** A type's
layout — its fields, its own size, for an enum its variants, and the move property
that follows from them — is what a size question reads, and what a move
question reads. A member checked while some layout is
still in flight could see a type with no size yet, or one that does not yet know
it moves, and which of those it saw would follow the order the declarations are
written in. So demanding a type lays it out and nothing more; its members wait.

**The mechanism is two queues and a count**, in `struct.c`:

- `structLayoutEnter` and `structLayoutExit` count the layouts in flight. They
  are called by `inodeTypeCheck` around the check of every type that holds
  values by value — a struct, an array, a tuple — through `structLayoutBegin`
  and `structLayoutEnd`, which also keep those types on a stack, outermost
  first: what a by-value cycle is named from (section 6). A reference answers
  its own size and a function signature has none, so neither counts there; a
  function declaration's signature, a variable's declared type and a type
  alias's target are each held as one, by `fnDclTypeCheck`, `varDclTypeCheck`
  and `aliasDclTypeCheck`, for another reason (below).
- `structTypeCheck` lays the type out, sets `TypeChecked`, settles its drop
  function, and puts the type in the **members queue**. An enum then lays out
  each of its variants not yet begun, an extension's copies of its base's
  variants among them (section 10.2) — unless one of them is in flight, which
  means the enum was demanded from inside that variant's layout. A sibling laid
  out there could hold that variant by value and find it unfinished, which would
  be a cycle only by the order of the walk, so the enum goes in the **variants
  queue** instead.
- When the count returns to zero, `structLayoutExit` works the queues: every
  layout a reference's target left waiting and every waiting enum's remaining
  variants first, counted as in flight so that nothing is checked until all are
  laid out, then the checks that read those layouts (next section), then each
  waiting type's members (`structCheckMembers`: the borrows a struct declaring
  lifetimes holds, every member in its `nodelist`, then its overload sets, then
  its traits' requirements), first laid out first, under a walk state of the
  type's own.

**Checking a member may begin new layouts**, from a signature or a body, and
when the last of those finishes the queues are worked from there, nested. A
function's signature is held as a layout in flight while it is checked
(`fnDclTypeCheck`), so a layout its signature begins works the queues only once
the whole signature is in place: the queue may hold a type whose method calls
this function, and that call reads the return type (rule 3). Before, a method of
a generic type's instance returning `Option[T]`, where that signature was the
first to name `Option[i64]`, had its caller checked mid-signature; the call's
type was still the unchecked `Option[T]`, and a `match` on it refused `Some`
as a bare generic — unless a field had named `Option[i64]` first
(`generic_signature_first`). A variable's declared type is held the same way
(`varDclTypeCheck`), and so is a type alias's target (`aliasDclTypeCheck`): a
global declared `g: Box[Svc]` above Svc lays `Box[Svc]` and Svc out, and Svc's
method, worked from the queue, reads `g`, which must already have the instance
rather than the generic call it was written as, or `g.post[J]` finds no generic
method and `g.at` no field (`generic_global_method`, `generic_global_field`,
`generic_global_module`, `generic_alias_instance`). So
when a use that demanded a type from a function body gets control back, that
type's members are checked — unless they were already waiting behind the ones
being checked, which is the same state a type in flight was always in. The
module walk itself needs nothing of this: whatever a declaration reaches is laid
out on demand, and its members are checked before the walk moves on.

**What it fixed.** Before, `structTypeCheck` laid a type out and then checked its
members in the same call, so a type demanded from inside another's layout had its
members checked while the demander was in flight. Measured on `2f3225cb`:
`struct S { t: T; }` above `struct T { fn g(self: &, s: S) }` was `ErrorNoSize` on
`s`, while the other order compiled; and an enum, which the module walk reaches
first through its first variant, had its own members checked inside that
variant's layout, so a by-value `self`, a static function taking the enum, a
function below it that a static function calls, and a struct field naming it
that a member's signature names were all refused as a cycle. The same window
made the enum look copyable to its members before its variants' move properties
reached it, and a struct or function written above the enum laid it out ahead of
any variant, so a value of an enum with a variant holding a move field could be copied twice
or moved out through a borrowed reference twice, clean. Laying out every
variant with its enum closes both (`move_flow_infection`).

**What it does not change.** A real by-value cycle is still refused, by the same
size question (section 6): one of its types is always asked while in flight.

### A reference does not demand its target

**Only by-value containment lays a type out.** A struct's field, an array's
element, a tuple's element and a variant's payload hold a value of their type,
so each asks that type its size, which is read from its layout. A reference of
any kind — `&T`, `*T`, `&Array[T]`, `&<Trait`, an owning one (`Uni[T]`, `Rc[perm, T]`,
`Arc[perm, T]`, a traced region's, with or without a lock permission), a
function reference — is one or two pointers whatever it points at, and an
`Option` of one is still one pointer, its null the `None`. So laying a
reference out never lays out what it points at.

**A reference's target is resolved, not laid out.** While a layout of a type
holding values by value is in flight (`structValueInFlight`),
`refTargetTypeCheck` checks the target with target mode set
(`structTargetEnter`): a name is bound to its declaration, a generic's instance
is made and memoized, an array's or a signature's parts are checked as types —
but a struct reached there that has not begun is not laid out. It waits
(`structTargetWait`, from `inodeTypeCheck`), and so does an instance of a
generic enum made there, with its variants (`genericEnumInstanceLayout`).
Outside any layout — a function's body — a target is laid out at once, as
before: nothing in flight can meet it there.

**A generic type's type arguments are named, not held.** `struct Node { kids
List[Option[Node]]; }` holds `Option[Node]` through the List's pointer as `List[Node]`
holds `Node`, so an argument that is itself an instance of a generic
(`fnCallTypeCheckNode`, `argsnamed`) is checked in target mode while a layout is
in flight: the `Option[Node]` is made and its layout waits
(`genericEnumInstanceLayout`). So is an argument written as the name of a
struct or an enum (`namesnamed`), when the generic's instances hold values by
value: `struct VL { items: List[V]; }` above `enum V { N(i64); L(VL); }` names V,
which a plain check would lay out inside VL's layout, finding VL in flight
through V's variant, though a List holds its elements behind a pointer; written
below the enum it always compiled. A trait's argument is still checked as it was,
since a trait's own members may ask what the named type is
(`Iterator[StrCharIndex]`), and so is a name that is an alias. The waiting
argument is not laid out to decide a member's `where` either
(`genericArgWaiting`; `genericLateWhere` settles it). Whatever holds the argument by value still demands
its layout when it asks for its size (`structTypeSettle`), so `Wrap[Option[Node]]`
as a field of Node, a `Result[Option[Node], E]`, an array or a tuple of it are
refused as before. A `where` that reads the argument's layout cannot wait for it:
a condition on the generic, its enum or an `is` entry still lays out the
argument it reads first (`genericTypeReadsArg`), so it is refused at the cycle
it would close. An `is` entry's condition on an instance of a generic trait
(`if T is Deserialize[T]`) reads no layout: no generic trait is a layout fact,
so it is answered by declaration and the argument waits
(`genericCondReadsLayout`).

**Every check that reads a target's layout waits too**, and runs once no
layout is in flight (`structWorkQueues`), after the waiting layouts and before
any type's members (`structDeferCheck`):

| Check | Reads | Now |
| --- | --- | --- |
| what a key may hold (`ErrorKeyBorrow`) | whether the target holds a borrow | `refKeyBorrowCheck`, waiting |
| a virtual reference's vtable (`ErrorGenericVtable`) | the trait's members and implementers | `structMakeVtable`, waiting |
| an array target's element (`ErrorNoSize`) and move flag | the element's layout | `arrayTypeFinish`, waiting (`structArrayWait`) |
| a function reference's parameters (`ErrorNoSize`) | each parameter type's layout | `varDclSizeCheck`, waiting |
| a function reference's lifetimes (`lifeSigCheck`) | whether each type holds a borrow | `fnSigLifeCheck`, waiting |
| whether an instance keeps its written type arguments | whether an argument holds a borrow (`lifeUseInstance`) | decided again (`genericInstanceUseSettle`) |
| the borrows a struct declaring lifetimes holds (`ErrorLifetimeUndeclared`) | whether a field's target holds one | `lifeStructCheck`, with every struct's members (step 9) |

Two kinds of check do not wait. **A condition on a generic** — a `where` on it,
on its enum or on a member — decides whether the instance exists, so where one
is written, `genericMemoize` lays the arguments out first (`structTypeSettle`),
target mode suspended (`genericConditioned`). An argument that is in flight
cannot be laid out first, and a type that holds an instance of a generic by value
is that argument when the instance is made from its own layout, as in `struct
Node { kids List[Node]; }`, so a **member's** clause that asks what an argument
is — a trait, a signature — is not decided then: the member is kept, and
`genericLateWhere` decides it as a check that reads layouts, once none is in
flight, or sooner, when something reads the instance's members
(`genericLateWhereNow`), since a body can be checked inside a layout (a type
fitting a bound structurally has its methods checked there). A clause naming a
type, `K is String`, reads no layout and is decided at once (nodes/generic.md).
An `is` entry's condition is part of
the layout and is decided at once. A `Sendable` clause standing
alone is the exception: whether a type may cross threads is answered
provisionally of one not yet laid out, noted, and judged again once every type
is (`genericSendableNote`), so it lays nothing out. That is what lets an
actor's handle, `Arc[opaq, actors.Mailbox[M]]` with `Mailbox[M: Sendable]`, come
before the message enum holding the handle by value
(`concurrency_actors_declared_last`). **The reference's own
region and permission** — a region ref, a permission, which lock fits which
region (`refRegionCheck`, `refLockCheck`) — are its kind, not its target, and
are checked with it as before. Whether a type may cross threads was already
asked of the whole type where something crosses (`itypeThreadBound`), and a
traced reference's place once every type is laid out (`regionTracedCheckAll`).

**A by-value use settles what a reference left waiting.** A field
(`fieldDclTypeCheck`) and a use of a type alias (`nameUseTypeCheckType`) call
`structTypeSettle` on their type, which lays out a waiting struct and finishes
a waiting array at once: the holder reads its move flag in its own layout. A
plain name or an instance demands its declaration anyway; an alias, whose
declaration was checked once, as a target, is what needs it — `struct Pairs {
pub p Pair; pub r &Pair; }` with `alias Pair = Array[Moving, 2]` written below
checks `r` first, fields being walked last first, and without the settle `Pairs`
was copyable (`struct_typecheck_layout_reference`).

**A layout left waiting keeps its expansion depth.** A generic instance made as
a target is laid out later, outside the instantiation that made it, so the job
carries `genericInstantiateDepth` and restores it while it runs: an expansion
through references, `next: *Box[Box[T]]`, is still refused at `ErrorInstDepth`.

**A function's signature is not inside a layout.** `fnDclTypeCheck` holds its
signature as a layout for the members queue's sake (above), but it holds nothing
by value, so it sets the stack's base aside (`structValueHold`) and suspends
target mode: a reference in a signature lays its target out before the
signature's lifetimes read it, as it always did.

**What it fixed.** Measured on `877be3a1`, each refused as `ErrorNoSize` "still
being laid out" in one declaration order and compiled in the other: `B_state`
holding `Option[A]` written above `A_state` holding `Option[A]` and `B`, each
held through `Uni[...]` (two actors holding each other's handles) — `Option[A]`
lays out `Some[A]`, which holds A, whose owning reference laid `A_state` out,
which found `Option[A]`'s `Some` in flight; a variant's `&W` or `Uni[W]` with `W`,
holding the enum, written below it; three such states in a ring; and an
actor's message enum, holding the handle by value, written after the handle or
its state (`concurrency_actors_declared_last`). Refused in
both orders: a function reference taking by value a struct that holds the
reference's holder, a reference to an array of one, and a raw pointer to a
generic instance holding the pointer's holder (`struct_layout_reference_order`).

## 5. Re-entry

Reaching a declaration that is `TypeChecking` and not `TypeChecked` is normal, not an
error. What it can answer depends on what was asked.

**Asked for a type, it answers.** Rule 3 says a declaration establishes its own
type before analyzing anything that could refer back to it, so the type is
already on the node. This is what makes mutual recursion work:

```cone
fn even(n: i64) i64 { if n == 0 { 1 } else { odd(n - 1) } }
fn odd(n: i64) i64 { if n == 0 { 0 } else { even(n - 1) } }
```

`even` reaches `odd`, which reaches `even` — whose signature is filled in, and a
call needs its callee's signature, never its body.

**Asked for a size, it has none.** That is section 6.

**Asked for a type it does not have yet, it is circular.** That is section 7.

## 6. Size

A field or a variable holds its type by value, so that type has to say how large
it is. `itypeNoSizeCause` answers, and there are six ways the answer is no:

| Cause | Where it comes from | Remedy the message names |
| --- | --- | --- |
| declared `@opaque` | the `@opaque` marker, `parsetype.c` | hold it through a reference |
| a body whose length a reference carries (`str`, `Array[T]`) | `itypeLenBodyElem` | hold it through a reference: `&str` or `Uni[str]`, `&Array[T]` or `Uni[Array[T]]` |
| a trait that is not `SameSize` | `structTypeCheck` | use a virtual reference, `&<Trait>` |
| a function signature | `fnSigTypeCheck` | use a reference to a function |
| a struct with an unsized field, or a tuple with an unsized element (or an array of an `@unsized` enum) | `structTypeCheck`, infectiously | fix that field or element — the cause is further down |
| a by-value cycle: still being laid out | rule 4 | break the cycle with a reference |

All six are one `ErrorCode`, `ErrorNoSize`. Six codes would be
indistinguishable to everything except the message, and the message is what the
author needs, so the cause lives in the text.

Which types have a size, and which a reference to the type can tell the size
of, are the markers `Sized` and `DynSized` (`itypeIsSized`, `itypeIsDynSized`,
granted in `genericTypeIs`): `DynSized` is every `Sized` type, an open trait
(its reference carries a vtable) and a body such as `str` or `Array[T]` (its
reference carries a count). A type declared `@opaque` and an `@unsized` enum are
neither. A type declaring either marker is `ErrorSizeMarkerUse`
(`structTypeCheck`).

**A reference answers its own size and never consults its target**, nor lays it
out (section 4, "A reference does not demand its target"). A pointer is
a pointer whatever it points at. That single rule settles every recursion case
without the field having to know which case it is in:

```cone
struct S { v: i64; next: &S }      // legal — S never asks itself
struct A { b: B }  struct B { a: &A }   // legal — B completes, so A gets its size
struct A { b: &B } struct B { a: &A }   // legal — neither asks the other
struct A { b: B }  struct B { a: A }    // error — A asks B, which asks A mid-layout
```

There is deliberately no recursion check. An unfinished struct has no size, a
finished one does, and the diagnostic belongs to the field that needed one, which
is also the better error: it names what to change.

**A type found in flight closes a by-value cycle, and the message names it.**
Only by-value containment lays a type out, so a size asked of a type still being
laid out — or of an enum with a variant in flight — is asked from inside a chain
of types each holding the next by value. `itypeNoSizeCause` hands the type, the
variant in flight for an enum, and the types its field walk passed through to
`structLayoutCycle`, which reads the rest off the stack of layouts in flight:

```
Error 1069: Field p cannot be held by value: P contains Q contains R contains P by value: infinite size. Break the cycle by holding one of them through a reference.
```

A `#size` or `#align` asked from a field's default is no by-value containment, though
it finds the layout in flight: `sizeofLayoutRefused` then names the default instead
(`fieldDclDefaultAsking`): "Mid's default for n asks #size(Top) while Top's layout is in flight".

An array or a tuple on the stack is part of the type holding it and is not
named. A tuple holds each element by value as a struct holds a field, so the
walk crosses a tuple to its first element with no size (`itypeNoSizeElem`) as it
crosses a field, with no hop recorded for the tuple. It crosses an array too,
but only to an `@unsized` enum, since a written array is already held to its
element's size where it is written (below): `struct N { k: (i32, N) }`,
the same with the tuple nested or inside an array, and a tuple of an enum whose
variant holds the struct are refused as the type held directly is. Were the type not on the stack, which no measured case reaches, the
message would be the old one, "is still being laid out, so it would have to
contain itself". ⚠ A function's signature demanded from inside a layout asks
its parameters' sizes there, and one in flight would be named as a by-value
cycle through the layouts outside it; no such case is in the corpus.

"Unfinished" is read only of a type whose size depends on what it holds. A
reference, pointer or array reference can itself be in flight — `alias QRef =
&Quad` written above `Quad` checks the reference first, which demands `Quad`
from inside it, and `fn get(self: QRef)` in `Quad` then reaches the same
reference mid-check. `itypeNoSizeOwnCause` answers a reference before the
in-flight test, as the rule above says it must; reading the mark first made an
alias above its type refused as a cycle and the same alias below it accepted,
which is the source-order dependence section 2 forbids.

**An enum has a size only when every variant does.** Its own mark says only that
its tag is settled, so a variant holding its own enum by value asks a question
the mark would wrongly answer yes to. See 10.2.

**An array's size is its length times its element's**, so an array of a type with
no size has none either — and then it is not a type at all, not even behind a
reference, because there is nothing to allocate. `arrayTypeCheck` says so where
the array type is written, which is the only site that can: a reference to such
an array asks it nothing. An array a literal builds is written nowhere, so
`arrayLitTypeCheck` asks of it what is asked below.

**No value of an `@unsized` enum exists.** Its variants differ in size, so a
deref of a reference to it has only the tag and the common fields to give, and
copying that, or storing it over another variant, retags without the payload the
tag promises. Sizes asked of variables and fields do not reach that: types can
hold such a value, and a body can use one without holding it.
`itypeHeldUnsizedEnum` says whether a type is the enum, or a tuple or array
holding it, and each place is refused (`ErrorNoSize`):

- **Types that would hold it:** a return type (`fnSigTypeCheck`, a function
  reference's signature included), a slice's element (`arrayRefTypeCheck`), an
  `Array[T]` body (`genericInstantiate`'s caller, before any method is cloned),
  an array literal (`arrayLitTypeCheck`), and a pointer indexed over one
  (`fnCallArrIndex`, since even `&p[1]` steps by the element's size). A
  pointer's arithmetic and the difference of two are refused for the same
  reason (`fnCallRefusePtrStep`).

A borrow of such a deref, `&*s`, infers `ro` where no permission is written, as
for any struct (`borrowTypeCheck`); the enum's `OpaqueType` flag does not make
it `opaq`.
- **Uses in a body:** a deref is typed without knowing whether its value or its
  place is wanted, and values are consumed by many nodes, so `byValueCheck`
  (`ir/byvalue.c`) walks each function body once it is typed, generic instances
  included, and refuses every expression of such a type that is not asked for as
  a place. The places are the operand of a borrow and the base of a field
  access; a method's receiver is a borrow by then, and a match or `is` through a
  reference has a reference for its subject. A node the walk has no case for is
  `errorUnreachable`, not a place. A body with an error of its own is not
  walked: the compile has failed already.
- **An open trait stored over:** the same walk refuses a target of an
  assignment or a swap whose type is an open trait ([assign](../nodes/assign.md)).
  Only the store is refused; the rest of what a deref of one may do is not asked
  here.

A whole variant stored or copied through a reference to that variant is not
refused. No store through a reference to the enum can change which variant a
slot holds, so the variant's size is the slot's.

**Opacity is infectious**, so the type a field names is usually unsized only
because of something several levels below it. The diagnostic names the
declaration that actually lacks the size, and uncounted lines name the hops:

```
Error 1069: Variable o cannot be held by value: Handle is declared @opaque, ...
... Outer has no size because its field w has type Wrapper
... Wrapper has no size because its field h has type Handle
```

The path is recovered by walking fields where it is reported, so it needs no
stored demand stack. That walk is depth-bounded — the type graph it crosses may
be cyclic, and it runs on error paths, where the tree is the shape nothing
checked.

**Repeated diagnostics are not suppressed.** One mistake several levels down
still reports once per level that holds it. Fixing that needs a `Failed` state
per declaration and a test at every reporting site; see section 13.

## 7. Circularity

Rule 3 says a declaration establishes its type before anything can recurse. Two
kinds cannot: a constant, and a variable or field whose type is inferred. Both
take their type *from* the very thing that might recurse, so there is no earlier
answer to give.

```cone
const A = B
const B = A       // error: A is defined in terms of itself
var a = a         // the same shape, for an inferred global
```

Detected without a new flag, since it is exactly "asked for a type, and the type
is still `unknownType` while under analysis". `ErrorCircular` is its code, and it
is not a variant of `ErrorNoSize`: "this type cannot tell you its size, hold it by
reference" and "this definition depends on itself" are not the same advice.

**A constant with a declared type has its type, but not yet its value.**
`const A: u32 = B` then `const B: u32 = A | 1u32` passes the type question, and
it is the value that recurses. A constant's value is folded into its literal
before its check ends (`litFoldConst`, [literals](../nodes/literals.md),
"Folding a constant expression"), so a chain of constant uses reaching a
constant still under check (`TypeChecking` without `TypeChecked`) has come
back round. The fold reports it, `ErrorCircular` again, at the use that closes
the chain, and replaces that use with a zero of its type, so nothing folded
from it reports a second time and no later walk of the chain loops.
`litWidenConst` declines such a chain rather than following it.

## 8. Generics and macros

A generic is not analyzed; it is a template. `structTypeCheck` and
`fnDclTypeCheck` both return early when `genericinfo` is set. Only *instances*
are analyzed — each a fresh clone that `genericInstantiate` checks as it builds,
memoized on `genericinfo->memonodes`. Macros expand by the same clone-and-check
path, the expansion a block binding each plain parameter's argument in a `let`
ahead of the cloned body, so the argument is checked as that `let`'s
initializer ([generic](../nodes/generic.md), "Macros differ from generics"). What
an argument is before the expansion — a `lazy` argument's type, the type
arguments a use leaves off — is asked of a copy checked as a trial, so the
argument itself is still checked once, where the expansion puts it. So instantiation is demand-driven, and rules 1 to 6 apply to instances
rather than templates. A generic's constraints are evaluated against the type
arguments before an instance is cloned: an unmet requirement refuses the
instance where it is asked for, and an unmet condition on a generic type's
method leaves the method out of that instance, unchecked
([generic](../nodes/generic.md), "Constraints").

**The marks cannot police this.** They find a cycle by returning to the same
node, and a generic instantiating itself at ever-larger arguments never does —
every instance is a new node with new arguments:

```cone
fn recur[T](x: T) T { recur[Box[T]](Box[T](x)).v }
```

Depth is the only thing that distinguishes an expansion that terminates from one
that does not, so `genericInstantiateEnter` counts it and refuses past
`TypeCheckLoopMax` (256) with `ErrorInstDepth`. All three macro expansion paths
— a parameterless name standing for its body, a call substituting arguments, and
a macro method called on a receiver or reached by an operator — go through `macroExpand` and are bounded
the same way. Past the limit it is the C stack that gives out, with no
diagnostic at all: measured, the generic form reaches depth ~702 and the macro
form ~2282 before it does, while the deepest legitimate expansion in the test
corpus is 1.

Depth alone bounds the stack, not the work. An expansion that expands itself
twice a level, at two different arguments, is a tree of 2^256 instances, and
each level the refusal returns through would start its next expansion down to
the limit again. So once `genericInstantiateEnter` has refused, it refuses
everything until the outermost expansion has unwound, reporting only what
reaches the limit itself: the compile ends with the limit reported on each line
of the innermost instance.

## 9. The walk context

**Each walk carries its own state**, `NameResState` and `TypeCheckState`. They
overlap on two fields and differ on three:

| Field | Meaning | In | Saved and reset by |
| --- | --- | --- | --- |
| `mod` | current module | name resolution | `modNameRes` |
| `loopblock` | innermost loop block | name resolution | `blockNameRes` |
| `fn` | current function | type check | `fnDclTypeCheck` |
| `typenode` | current type | both | `structNameRes`, `structTypeCheck` |
| `scope` | 0 global, 1 signature, 2+ blocks | both | `fnDclNameRes`, `fnDclTypeCheck`, `blockTypeCheck`, `fnSigTypeCheck` |

Demand means jumping from the middle of one function's body into an unrelated
declaration, so everything above describes somewhere else at that moment.
**Entering a declaration saves and resets what it changes**, which is what makes
analyzing a declaration independent of where it was analyzed from.

**The two are separate deliberately**, so that `pstate->fn` inside a name
resolution function fails to build rather than reading a field it must not.
Measured, no function takes both. One merged struct would compile perfectly
well — and would hand every `*NameRes` function an `fn` it must never read, and
every `*TypeCheck` function a `mod` and `loopblock` it must never read. Two
structs make that a compile error instead of a convention.

**One more piece of state rides the walk and is not in `TypeCheckState`:** what is known of
the variant each name of an enum's type holds along the path being checked (flow typing,
[narrow](../nodes/narrow.md)). It is file-static and saved and cleared by
`fnDclTypeCheck` (`narrowFnBegin`), so a declaration reached by demand starts with
nothing known and gives back what it was given.

`loopblock` is read only during name resolution, which is still one eager
source-order pass, so demand cannot reach it. `scope` is consumed during type
check by `clonePushState`, which gives a cloned lifetime node its `life`, and by
the variables `contentsLower` declares for a `<-` list (its receiver's borrow,
a construction's value, a count and its index), which it gives the scope of the
blocks it builds, and by those `eachLower` declares for an `each` (the source's
holder, a cursor, a slice and its index, a pass's item), each given the scope
of the place it has in the finished loop.

## 10. Order of resolution within a declaration

Steps marked **→** are where a demand can leave and re-enter.

### 10.1 Struct and trait

1. If it is a generic template, stop. Only instances are analyzed.
2. **→** Analyze the base trait.
3. Propagate the base trait's closed-type flags (`SameSize`, `HasTagField`). A
   variant must be declared in the same module as its enum, and a type outside an
   enum may not join its variant set. If name resolution did not take the base trait
   in — it was an instance of a generic, which exists only now — insert a
   placeholder for it at position 0.
4. **→** Analyze every trait name resolution took in, then walk fields
   **backwards**: expand any placeholder still standing — splicing in the
   trait's fields and inheriting its methods, as name resolution does, or refusing
   an instance of a generic enum that an `is` list named — and
   **→** analyze each ordinary field. Backwards so that splicing does not
   invalidate the position. Then expand any fold clause name resolution left
   (a field whose type was an instance of a generic), and refresh every folded
   copy from the field it stands for, **→** demanding that field's check.
5. Index the fields. Compute infectious flags from them: `MoveType`,
   `OpaqueType`, `ZeroSizeType`. (Whether it may cross threads is asked of
   the whole type when something crosses: `itypeThreadBound`.) Validate the tag field marked at
   parse; any other enum-typed field is refused.
6. `final` forces `MoveType`; `clone` does not clear it, since no copy calls
   `clone` and a bitwise copy of a finalizing value is finalized twice. Propagate
   infection up to base traits, but not into a built-in one (`Move`, `Copy`,
   `RegionRef`). A declared `is Move` was marked at name resolution; a declared
   `is Copy` is checked against the result with the members (`structCheckCopy`,
   `ErrorCopyMove`), once every variant is laid out.
7. **Size is now known**, and `TypeChecked` is set here — meaning laid out.
8. Settle the drop fn: validate `final`, and generate a `drop` if a field needs
   finalizing — but not on a trait or an enum, whose methods are its
   implementers' and would make that `drop` a requirement on each of them.
   Part of the layout, because each method's flow pass finalizes a
   by-value `self`, or a local of this type, only if the type has one by then.
   The generated `drop` is built lowered and carries `TypeChecked` from birth.
8a. Put the type in the members queue. **→** An enum lays out each variant not
   yet begun, or waits in the variants queue if one is in flight (section 4,
   "Layout before members"). The layout ends here.

Steps 9 and 10 run from the members queue (`structCheckMembers`), once no
layout is in flight:

9. Hold a struct declaring lifetimes to naming every borrow it holds
   (`lifeStructCheck`): here rather than in the layout, since a field's
   reference does not lay out what it points at, and whether that holds a
   borrow is read from its layout. **→** Analyze every member — methods, static
   functions, statics — then each overload set the type declares.
10. **→** Verify each mixed-in trait's method requirements against the signatures
   now known: a name the type declares itself must have the one candidate of the
   trait's signature, and a requirement with no body is unmet in a struct — an
   `extern` method has no body here and satisfies it, being defined elsewhere. Each
   requirement is analyzed first, under the trait's walk state. This type may have
   been demanded from inside the trait's own step 9 — a static function written
   above the requirement names it in its signature — and an unchecked requirement
   matched nothing, so whether a variant or an implementer conformed followed
   source order.

Steps 2, 4 and 8a are where recursion arrives; the members queue is why a method
at step 9 may use its own type, or any type, by value, and step 8 why it
finalizes one. The members themselves — which fields and which
default methods a type inherits — were settled by name resolution, which builds
the dictionary whole before any body is resolved; see [struct](../nodes/struct.md).

### 10.2 Enums and variants

An enum is not a node kind. It is a `StructNode` carrying `EnumType`, with
`HasTagField` and — unless it declined the padding — `SameSize`, whose variants are
written inside its body.

- **The variant list is complete at parse time.** `parsetype.c` adds each variant
  to the enum's `derived` list and settles its tag number as it parses, whether the
  author wrote the value or it was assigned in sequence. **An enum that extends
  another is the exception**: name resolution puts its copies of the base's variants
  at the front of its list and numbers its own from there, since the values the
  base's variants hold are not known until the base is resolved.
- **An extension's copies are laid out by the extension's layout**, with its own
  variants (step 8a), since they are no module's nodes; their members wait in the
  queue like any variant's, so a copy's method body that builds an added variant by
  value finds it finished however the extension was reached. A generic extension's
  copies are templates, so nothing reaches them, and each instance of the
  extension instantiates its copies with its own variants (`genericMemoize`) and
  lays them out with them. **A generic base is an
  instance**, written with its arguments, so type check is where it exists: the
  extension's `extendsbase` is checked into it, and the placeholder standing for it
  is expanded into the extension's fields, and into each copy's through its enum, as
  a generic enum's are into its variants.
- **A base enum and an extension of it never substitute for each other**, in either
  direction, and type check is what enforces it: two `EnumType` declarations are
  refused in `structMatches` ahead of its structural test and in
  `structVirtRefMatches` ahead of its mapping. Both would otherwise say yes, because
  an extension's fields are clones of its base's and its members are the base's. What
  the refusal buys is the exhaustive match: a base-typed value can then only hold one
  of the base's own variants. **Membership is one enum per variant**: `structMatches`
  answers a variant against an enum by its `basetrait` chain alone, padded or not, so
  neither a base variant nor an extension's copy passes as the other enum by the
  structural test the shared discriminant would otherwise satisfy.
  [struct](../nodes/struct.md), "An enum extending an enum".
- **Analysis never computes an enum's size.** `genlSameSizeTrait` sizes each
  variant and pads to the largest at *generation* time.
- **Analysis does settle the discriminant's width and sign**, because those follow
  the tag values rather than the variant count and generation cannot see a
  pinned value. `structSetTagWidth` is where, in step 5 of the struct sequence,
  after the variants' numbers are known and the enum's declared integer type is
  checked — or, for an instance of a generic enum, from `genericMemoize` instead,
  once per generic, after the instance and its variants are checked. A value a
  declared type cannot hold — past its range, a negative sign counting, as for any
  integer literal — is `ErrorTagWidth`, and so is one the width and sign an
  extension's base already settled cannot hold: they share the node the width is
  written on.

The rule that a derived type lives in the same module as its enum keeps the first
two true.

**An enum's `TypeChecked` mark does not mean it has a size.** It means its
*own* fields are laid out, which begins with the tag. Its variants are laid out
after that, each taking the enum as its base — so the enum is marked before the
variants that determine its size are done. The module walk usually reaches the
enum through its first variant, which demands it as its base; then that variant
is in flight while the enum is laid out, and the enum's other variants wait until
it is done (step 8a). Anything asking an enum for a size inside that window has
to ask whether a variant is still being laid out as well; `itypeVariantPending`
is that question, and section 6 is where it is asked. Without it a variant could
hold its own enum by value, which compiled clean and generated a layout with the
field dropped. No member is ever checked inside the window: members wait until
every layout is done, variants included.

The question is whether a variant is *in flight* — `TypeChecking` without
`TypeChecked` — not whether every variant has finished. A variant not yet begun is
not on the demand stack, so it cannot close a cycle with whatever asked, and if
it does hold the enum by value its own field asks again once it is in flight, and
is refused there. Counting it as pending made the answer depend on source order,
which the rules of section 2 together forbid.

### 10.3 Function and method

1. If it is a generic template, stop.
2. **→** Analyze the signature: parameters, then return type. **The type is now
   established** — this is rule 3, and it is why mutual recursion works.
3. If the signature raised anything, stop. A body checked against a signature
   that failed reports again at every use of the types that check was meant to
   establish. A compute entry point's signature is then held to what a
   dispatch binds (`fnDclComputeCheck`): no return value
   (`ErrorComputeSig`); each parameter core's `Invocation`, at most once, a
   slice or a struct by value, at most seven of the last two (`ErrorComputeSig`);
   and what each buffer holds 32-bit numbers and structs and fixed arrays of
   them, walked field by field (`ErrorComputeData`), on every target, so the CPU
   and the GPU agree on one source ([GPU Compute](../../../../doc/manual/conc-gpu.html)).
   These do not stop the body's check.
4. If it is an intrinsic declared in core, with its meaning from the registry,
   **→** analyze the type it acts on (its instance's type argument), which must
   have a size (`ErrorIntrinsicType`, reported at the call that instantiated it),
   and stop: it has no body ([intrinsic](../nodes/intrinsic.md)).
5. If there is no body, or it is a trait's default method, stop.
6. Check that a method's `self` parameter matches its enclosing type.
7. Turn an implicit final-expression return into an explicit one.
8. **→** Analyze the body, with `fn`, `scope` and `extend` saved and reset:
   a function demanded from inside another's local declaration would
   otherwise make a temporary its own borrow reaches a hidden local of the
   other function's block (`varDclExtendTemp`).
9. Run flow analysis on the body — escape, permission, lifetime, move — and skip
   it if this function raised anything. First **→** analyze the globals of the
   function's module, and the `static`s of its structs that are not generic, not
   yet analyzed (`modDemandGlobals`): flow asks what a `var` global can reach
   of the globals analyzed so far, and its answer must not follow where they are
   written. Only for a function of the module the driver is checking, and not
   while a layout is in flight ([flow](flow.md), "The gate"). What those
   declarations report does not count against this function.

Steps 3 and 9 both compare the error count against the one this call entered
with, so each is about this declaration alone and not about whatever failed
elsewhere, whichever walk arrived at it.

### 10.4 Variable, field and constant

1. **→** Analyze the permission, then the declared type, held as a layout in
   flight so that the members queue it may fill is worked only once the type is
   on the node (rule 3; section 4, "Layout before members").
2. If there is no initializer, the type must have been declared.
3. **→** Analyze the initializer, coercing it to the declared type; if no type was
   declared, **the type becomes the initializer's**; a declared borrowed-reference
   type is replaced by a copy carrying the initializer's lifetime. For this shape, steps 1 and
   3 are the same step, which is what section 7 is about.
4. A global or parameter requires a literal initializer; so does a field default. A `let` global's
   other value is a setup its module runs before its `init` (`modAddSetup`).
5. The type must have a size — rule 4's report site.

A global or `static` is noted for flow (`reshapeNoteGlobal`) once its declared
type's layout is done. Until then it is under way (`reshapeGlobalUnderWay`), so
that a function the layout's members queue checks can note it first
(`reshapeNoteUnderWay`).

### 10.5 Module and program

1. **→** Analyze imports first. A module's swept files are not modules and are
   not visited separately.
2. Iterate the declarations and analyze each. Demand pulls forward whatever a
   forward reference needs; one already analyzed returns at once. A type reached
   here is laid out, and its members are checked before the walk moves on, once
   no layout is in flight (section 4, "Layout before members").

## 11. Diagnostics type check owns

| Code | Raised when |
| --- | --- |
| `ErrorNoRefType` (1074) | a reference or slice type never says what it refers to — `refTypeCheck` and `arrayRefTypeCheck` are its only two sites |
| `ErrorNoSize` (1069) | a value's type cannot say how large it is — six causes, named in the message; or an `@unsized` enum's value is held or used |
| `ErrorSizeMarkerUse` (1296) | a type declares `Sized` or `DynSized`, which the compiler grants from the type's size |
| `ErrorImmutableWrite` (1297) | `mut`, `mut1` or a lock permission written on a reference to a type declaring `Immutable` (`refImmutableBan`, from `refTypeCheck` and `borrowTypeCheck`) |
| `ErrorSoleOwnerMut` (1507) | `mut` written on an owner of a region declaring `Move` (`refSoleOwnerPermCheck`, from `refTypeCheck` and `refvirtTypeCheck`) |
| `ErrorCircular` (1068) | a constant or inferred declaration is defined in terms of itself. Name resolution raises the same code for two types that each extend or name the other in an `is` |
| `ErrorInstDepth` (1067) | generic or macro expansion nests past `TypeCheckLoopMax`; also a chain of instances each made by checking the previous one's members (`structInstanceNest`). The backstop for Bug 71, whose rule is: an instance whose template already appears in its parent chain gets its members checked only when a call needs them, or a construction outside the member check that created it; every other instance stays eager (`StructNode.memlazy`, `structMembersUse`). What goes unreported is in [generic](../nodes/generic.md), "A nested instance of its own template" |

**`ErrorRecurse` (1049) is retired and its number must not be reused.** It
refused every re-entry, which rule 4 replaced: a reference answers its own size,
so a type reached again through one is not an error.

A diagnostic reported on a node that came from an instantiation names what
expanded it, and what expanded that, outward. That trace is capped at four
frames: ordinary code nests one or two deep, and a runaway expansion caught by
`ErrorInstDepth` would otherwise bury the diagnostic under hundreds of identical
frames.

## 12. Settled deliberately

Kept so that reopening one is a decision rather than a rediscovery.

| Question | Answer |
| --- | --- |
| Does the name-resolution gate change? | No. One eager pass, global gate. |
| Is name binding tracked as its own state? | For a module and a type only, by name resolution's own two marks, so that a type may be resolved ahead of the walk when another type names it as a base. Nothing else asks, and type check never reads them. |
| What state does demand need? | None beyond the two marks, read rather than refused. |
| Does anything need "complete" beyond "laid out"? | No consumer exists. A `SizeKnown` field on `ITypeNodeHdr` would separate "laid out" from "methods checked", but `TypeChecked` at the layout point already says the first and nothing asks for the second. Do not add one. The members queue needs no mark either: a type joins it once, where its layout settles. |
| Is layout-before-members two passes over the module? | No. A type is laid out on demand, as before, and its members wait in a queue that is worked whenever no layout is in flight. Two passes would still need demand for a layout reached across modules or from a generic instance, and would check a type's members far from the declaration that reached it. |
| Should a size question have five codes? | No. One code, cause in the message. |
| How does `await x` find what to wait on for a library type (`awaitMethod`, `ir/exp/await.c`)? | The order is fixed: a behaviour's call (`awaitMessage`), then an `Awaitable[R]` (`awaitOperation`), then a `Future[T]` (`awaitFuture`), the last two known by type identity; only when none matched is the operand's type searched for a method named `await` (`iNsTypeFindFnField`, the lookup other convention methods use; C#'s `GetAwaiter`). The method takes only `self`; the operand is rewritten to the call `x.await()` (marked `FlagRcvChecked` so the operand is not checked twice) and goes through `awaitOperation` or `awaitFuture` on the call's type, so the IR of every existing await is unchanged and the reply protocol knows nothing of the type. A behaviour's call is always the behaviour's call: an `await` method on its result type does not apply to it. A method taking more than `self`, giving neither ground type, or overloaded is `ErrorAwaitMethod`; a type with no such method is still `ErrorAwaitNotFuture`. |
| Why a method, rather than a third identity case for each library type, or a typed reply? | The two ground cases differ only in how the wait starts (an operation is started at the seam with the envelope, a future parks it as a waiter), which the returned type already says. A library type then builds its answer with `Awaitable[R].make` or `.of`, which carry the exactly-once contract, so a `FutureSet` is awaitable (`await set`) with no compiler knowledge of it, and no reply-protocol change or typed `Reply` is needed. |
| Should a repeated diagnostic be suppressed? | Not for now. It needs a `Failed` state per declaration plus a test at every reporting site. |

## 13. Hazards

- **Diagnostics come out in dependency order, not source order.** Per-line
  annotations in the test suite are unaffected; anything asserting a count or a
  sequence is not.
- **The suite cannot assert an absent check.** Where a rule is unenforced the
  corpus records it by establishing the opposite, so a scenario that starts
  failing may be one a change correctly invalidated.
- **Anything new that reads a reference's target as the reference is checked
  must wait.** A reference never demands its target's layout (section 4, "A
  reference does not demand its target"), so while a layout is in flight the
  target may not be laid out yet: a check reading its fields, its flags, whether
  it holds a borrow or its vtable goes through `structDeferCheck`, as each of
  section 4's table does, or reads a half-made answer that nothing reports.
- **A body can be checked inside a layout in flight.** Layout before members
  keeps the members queue from running while one is, but demand does not wait:
  deciding a bound a type fits structurally checks the type's methods, bodies
  included (`genericDemandMatch`), wherever the instance is made — a field's
  type, a signature, a global's held declared type. So such a body can meet
  what the queue has not reached yet. An instance's members whose `where`
  waited are decided when something reads them (`genericLateWhereNow`), unless
  an argument is itself in flight, when they stay undecided until the queue
  (`generic_global_where_member`). A global read in a method its own declared
  type's bound checks still has the generic call it was written as, since the
  instance is stored only once its check returns: `g.at` in Svc's method, with
  a program's own `g: Host[Svc]` and `S: Hosted`, is `ErrorNoMeth`.
- **One declaration's error can silence another's body.** `fnDclTypeCheck` skips a
  body when the error count moved during its signature's check, and demand can
  run other declarations inside that check — a signature naming an enum lays the
  enum out, and the queues then check its members there. An error in one of them
  skips the function's own body. Measured the same before and after layout-before-
  members; the gate would have to count only errors reported on the signature.
- **Node `flags` bits are not one namespace.** Check every declaration family
  before claiming a bit, not just the type block. A collision has no
  diagnostic: `0x0040` overlapping `HasTagField` stops type checking every
  enum and reports nothing.
- **An ordinary `assert` is a no-op** in the release build: it compiles to
  nothing under `/DNDEBUG`. A site that means *unreachable* calls
  `errorUnreachable`, which reports `ErrorUnreachable` and exits. Do not write a
  new `assert(0)` expecting it to catch anything shipped.
- **A node built during analysis takes the lexer's position**, which by then is
  the end of the file. `newNode` reads `lex->tokp`, so an injected node points at
  nothing unless `inodeLexCopy` is called on it.
- **The seven type properties crowded into `flags`** — `MoveType`,
  `OpaqueType`, `ZeroSizeType`, `TraitType`, `SameSize`, `HasTagField`,
  `NullablePtr` — would be better in `ITypeNodeHdr`. Analysis neither needs that
  nor makes it worse.

## 14. Code pointer map

| File | Function | Purpose |
| --- | --- | --- |
| `conec.c` | `doAnalysis` | runs name resolution, gates on errors, then walks the program for type check, then judges where traced references are held (`regionTracedCheckAll`), what crosses threads where it was not settled (`genericSendableCheckAll`), and what an actor's messages and initializers carry (`actorCheckAll`, `ir/types/actor.c`), each of which needs every type laid out |
| `ir/types/actor.c` | `actorCheckAll`, `actorStateMember`, `actorIsState`, `actorOfState`, `actorOfBehaviour`, `actorMessageOfSend`, `actorMessageNamed`, `actorTraitWanted`, `actorTraitCoerce`, `actorTraitMeets`, `actorMessageReturns` | an actor's crossing parameters, and its behaviours' returned types, refused where not Sendable; a traced reference made or held in an actor's state, parameters or method bodies (`actorRefuseGc`, a stopgap); the member of an actor's state a use through its handle names, reported as private (`fnCallLowerMethod`'s missing member); whether a struct is an actor's state, whose behaviours its dispatcher runs, whether a method is a behaviour, and what the parser generated for it (`ActorInfo`; a generic actor's is registered in its type parameters, and each instance of its handle gets an info of its own the first time one is asked for (`actorInstance`): the instance's counterpart of each node, found by the names and the place among those so named, a field by its name, the state's instance being the type of the instance dispatcher's first parameter, so asking for it instances the state; `actorCheckAll` judges each instance, naming it, and `actorIsMessage` has the thread check take a generic actor's message enum at its word, as a plain actor's is, since the parameters it carries are what is judged); which message a handle's method sends, and which a name on the state names; an actor trait's handle, wanted where an actor's handle is given, converted by the language (`iexpMatches` answers `ConvByMeth`, `iexpCoerce` calls `actorTraitCoerce`): the actor is checked to have each of the trait's behaviours, `pub`, with the same parameter and returned types (`ErrorActorTraitConform`, naming each it lacks), and the value becomes a call of the trait's generated `wrap` on a borrow of the handle, the borrow's coercion to the trait's virtual reference being what makes the (actor, trait) vtable; for an instance of a generic trait's handle what the trait asks is read off the instance's own methods, and an `await` on one gives what its future holds; and a bound naming an actor trait (`[S: ChunkSink]`) is met by an actor that conforms (`actorTraitMeets`, `genericConditionValue`), the generic body then calling the actor directly |
| `ir/exp/await.c` | `awaitTypeCheck` | an `await` stands in a behaviour (`ErrorAwaitPlace` anywhere else, an actor's `fn` among them: its `init`, its `final`, a helper, the message saying to await at the top of a behaviour and push the synchronous work down); its value is its operand's, unless the operand sends a behaviour: one returning nothing is refused (`ErrorAwaitVoid`), and for one returning a value the call is made the handle's method sending it awaited, its last argument the reply's envelope (`AwaitReplyNode`), and the `await`'s value is what the behaviour returns (`awaitMessage`); or the operand is an operation, an instance of the actors package's `Awaitable[R]` (`actorAwaitableResult`), and the `await`'s value is its `R`, an `await` whose value is unwanted -- its own statement, or the last of a behaviour returning nothing -- warned by the block that drops it (`WarnDiscard`, `discardCheck`), and compiled, the answer dropped; or the operand is a future, an instance of the actors package's `Future[T]` (`actorFutureResult`), and the `await`'s value is its `T` (`awaitFuture`). Its operand is checked as `actorAwaitOperand`, so that a behaviour's call there is sent awaited, not made a future's. Or the operand's type has a method named `await` taking only `self` (the convention; C#'s `GetAwaiter`): the operand becomes the call `x.await()`, which must give an `Awaitable[R]` or a `Future[T]`, and the `await` is that case (`awaitMethod`; a method taking more, or giving neither, is `ErrorAwaitMethod`), so the reply protocol knows nothing of the type. An `await` on anything else is refused once flow has walked it (`ErrorAwaitNotFuture`, `awaitSplitOrReport`). What its seam does is flow's ([Flow](flow.md), "A seam") |
| `ir/exp/yield.c` | `yieldTypeCheck` | a `yield` stands in a generator's `next` (`ErrorYieldPlace` anywhere else); its value, the `Some(value)` call the parser wrote, or a sub-generator's own result, is coerced to the type `next` gives (`ErrorInvType`, worded for the generator) and checked as a `return`'s is for a borrow of its own storage ([Flow](flow.md), "A yield") |
| | `selfActorTypeCheck` | `selfactor` stands in an actor's method but its `final` (`ErrorSelfActorPlace`), its `init` included, lowered to a call of the actor's generated `<Actor>.self'` on the method's `self`, which flow walks as a use through an init's `self` (`fnCallFlow`), refused before the state is filled |
| | `selfActorSend` | from `fnCallLowerMethod`: a call of one of an actor's behaviours on its state, anywhere but its dispatch function, is a send: the receiver becomes the handle, `<Actor>.self'` on the method's `self`, and the handle's method sending it is selected. In the `init` it is a send like any other: the init runs on the state in the actor's block (`parseactor.c`). In the `final`, outside the actor's methods, or through a state that is not the method's own `self`, it is `ErrorBehaviourSend` |
| `ir/exp/typelit.c` | `typeLitStructCheck`, `typeLitNewChecked` | where a positional literal's expected types come from: each value is coerced to its field's type; for a struct with a single non-generic `init` and no more arguments than it has parameters, each argument takes its expected type from the matching init parameter instead (the `onesig` path of `typeLitNewChecked`), so `S(None, 3)` needs no `None[T]`; with several `init`s (an overload set), an argument takes the type every `init` that takes that many arguments declares for it (`fnCallArgAgreed`, as a call's overload set does), and none when they differ; with more arguments than the init has parameters the fields are used. A generic struct whose type arguments are written (`S[u64](None, 3)`) is an instance, so the above applies to it |
| `ir/exp/typelit.c` | `typeLitNewChecked` | an actor's state constructed, by its fields' names or by an init it declares, anywhere but its handle's initializer and its init's fill of its `self` (`typeLitSelfFill`, set by `assignTypeCheck`) is `ErrorActorStateInit`: it would be a state in no actor, from which `selfactor` makes a handle to nothing. The state is also a move type whatever its fields (`structTypeCheck`), so it is never copied out through a method's borrow (`ErrorMoveOut`) |
| `ir/inode.c`, `ir/types/actor.c` | `inodeTypeCheck`, `actorFutureCall` | a call of a handle's method sending a behaviour, whose value is kept (its expected type neither don't-care nor void, and it is not an `await`'s operand): for a behaviour returning a value it is made a call of the handle's method that makes and sends for a future, and its value is the `actors.Future[T]`; for one returning nothing it is refused (`ErrorFutureVoid`). As a statement of its own it stays the send, fire and forget |
| `ir/inode.c` | `inodeTypeCheck` | the dispatch switch, where both marks are set and tested, and where a struct, array or tuple layout is counted in flight; and the loud window of a declaration first reached inside a trial that the trial did not make (section 4, "A trial does not own what it reaches") |
| | `inodeTypeCheckAny` | the same with no expected type |
| `ir/itype.c` | `itypeTypeCheck` | check a node expected to be a type |
| | `itypeNoSizeCause`, `itypeNoSizeExplain` | the six causes of section 6, and the hop-by-hop trace |
| | `itypeHeldUnsizedEnum` | the `@unsized` enum a type holds by value — section 6 |
| `ir/byvalue.c` | `byValueCheck` | every use of an `@unsized` enum's value in a typed function body — section 6 |
| | `itypeVariantPending` | whether a variant of an enum is still being laid out — section 10.2 |
| `ir/iexp.c` | `iexpTypeCheckAny` | check a node expected to be an expression |
| `ir/types/struct.c` | `structTypeCheck` | the layout, steps 1 to 8a of section 10.1; sets `TypeChecked` at the layout point; `structSetDropFn` is step 8 |
| | `structCheckMembers` | steps 9 and 10, run from the members queue; `structCheckTraitReqs` is step 10 |
| | `structLayoutEnter`, `structLayoutExit` | the count of layouts in flight, and the queues worked when it returns to zero — section 4, "Layout before members" |
| | `structLayoutBegin`, `structLayoutEnd`, `structLayoutCycle` | a by-value layout in flight, kept on the stack a by-value cycle is named from — section 6 |
| | `structValueInFlight`, `structValueHold` | whether a by-value layout is in flight, and a function's signature setting those outside it aside |
| | `structTargetEnter`, `structTargetWait`, `structDeferLayout`, `structDeferCheck` | target mode, and the layouts and checks a reference's target left waiting — section 4, "A reference does not demand its target" |
| | `structTypeSettle`, `structArrayWait` | a by-value use settling what a target left waiting; an array target's element size waiting |
| `ir/types/reference.c` | `refTargetTypeCheck` | a reference's, pointer's or slice's target resolved, laid out only where no layout is in flight; `refKeyBorrowCheck` and the vtable wait with it |
| `ir/stmt/fndcl.c` | `fnDclTypeCheck` | the nine steps of section 10.3, including both error-delta gates |
| | `fnDclComputeCheck`, `fnDclComputeData` | a compute entry point's signature, and what its buffers hold (step 3) |
| `ir/stmt/intrinsic.c` | `invocationIsCore` | whether a type is core's `Invocation`, known by its name and its package |
| `ir/stmt/intrinsic.c` | `intrinsicDclTypeCheck` | step 4 of section 10.3: a declared intrinsic's type argument must have a size |
| `ir/stmt/vardcl.c` | `varDclTypeCheck` | section 10.4 |
| `ir/stmt/module.c` | `modDemandGlobals` | before a function's flow, its module's globals and its structs' `static`s checked — step 9 of section 10.3 |
| `ir/stmt/module.c` | `modTypeCheck` | imports first, then the module-trait check, then declarations — section 10.5 — then, for a `main` returning a Result, the function the entry calls in its stead (`propagateMainResult`, `ir/exp/propagate.h`), and last `modLifecycle` |
| `ir/exp/discard.c` | `discardCheck` | a statement that throws a value away: warned (`WarnDiscard`) when the value is of a `@mustUse` type (core's `Result` is one; an `Option` is not) or is an awaited operation's answer; asked by `blockStmtTypeCheck` and by `blockTypeCheck` for a last line that ends in `;`. `_ = f();` is an assignment and is not one |
| `ir/exp/propagate.c` | `propagateLower` | `x?`: the block the parser made, finished once `x` is checked — the test, the binding of what `Ok` or `Some` holds, and the early return of the failure, its error converted to the function's ([Block](../nodes/block.md), "Type check"); or, inside a `try` block of the same function, a `break` aimed at the block |
| | `propagateTryEnter`, `propagateTryFinish` | a `try` block: its last value held and wrapped as the success, its type the context's or read off its `?`s, and the values of the breaks its `?`s leave by ([Block](../nodes/block.md), "Type check") |
| `ir/stmt/module.c` | `modLifecycle`, `modThreadLocalCheck` | once every global's type is settled: the module's `init` and `final` checked as `fn @initpure init()` and `fn final()` (`ErrorModLifecycle`), each global without a value reported where the module has no `init` (`ErrorGlobalUninit`), and a thread-local global whose type needs finalizing refused (`ErrorThreadLocalFinal`). No global is finalized. [module](../nodes/module.md), "Init and final" |
| `ir/stmt/modtrait.c` | `modTraitCheck`, `modTraitTypeCheck` | what a conforming module has for each member of its module trait against the member's shape — one candidate of exactly the signature, or a global of the type and permission — each difference `ErrorModTraitMismatch` at the `is`; the trait's own members' signatures and globals, never a default's body, which each copy checks. [module](../nodes/module.md), "Module traits" |
| `ir/meta/generic.c` | `genericInstantiate`, `genericInstantiateEnter` | instantiation, memoization, and the depth bound |
| `ir/clone.c` | `clonePushState`, `clonePopState` | the one place type check hooks a name |
| `ir/ir.h` | (`TypeCheckState`) | the walk context of section 9 |

## 15. What lives elsewhere

| Question | Note |
| --- | --- |
| What a check actually decides — coercion, overloads, casts, borrows | [Type Check Reasoning](type-check-reasoning.md) |
| What may be assumed already bound, and why the gate exists | [Name Resolution](name-resolution.md) |
| Moves, aliasing, drops — what runs at step 9 of section 10.3 | [Flow Analysis](flow.md) |
| Node headers, marks as flag bits, the sentinels | [IR Nodes](../nodes/_index.md) |
| How to re-measure any claim here | [Measuring](../diagnostics/measuring.md) |
