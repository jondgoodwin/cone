**The premise is that there is no perfect memory management strategy.** Tracing
GC and reference counting are flexible and nearly invisible, and are usually the
slowest in throughput and the least predictable in responsiveness. Arena and
pool can be 10-20x faster. Single-owner is often faster still. Each trades
throughput, responsiveness, safety, convenience, memory consumption, runtime
size and type restrictions differently — so **a language that picks one strategy
for you fits some programs and misfits others.**

**The aim** — the author's term for it is **gradual memory management** — is to
let the programmer choose *per object*, and to **mix strategies within one
program**: high-performance strategies where the data structures are amenable,
slower and more flexible ones to fill the gaps. Each region is an importable
library package implementing one strategy, named at the allocation site, with
borrowed references used to shed the overhead wherever region oversight is not
needed. Safety is preserved across all of it.

**The distance** is large and worth stating plainly. Two regions ship in the
core package, `Uni` and `Rc`, and a third, `Arc`, in the `sync` package (`Rc`
with its count changed atomically, declaring the built-in marker
**`ThreadSafe`**, which the thread check asks of a reference's region: an owner
that may be aliased crosses threads only in a region declaring it, so
`Arc[imm, T]` crosses and `Rc[imm, T]` does not; outside core, as Rust keeps `Arc` in `sync` and out of the
prelude **[Jon 27 Sep]**, so `Arc` is a name only of modules that fold it in,
`import sync use Arc`), all written in Cone. A user can define a region the
same way — a struct declaring `is RegionRef`, whose `alloc`, `init`, `aliasRef`,
`dealiasRef` and `free` the compiler calls, and whose `alloc` may ask for the
value's **type record** (core's `TypeRecord`: its size, alignment, finalizer
and trace) by taking one after the size. A region may declare itself
**`Traced`** beside `RegionRef`: every type's record then carries a trace that
hands each reference into the region a value holds to the region's `mark` (with
the reference's permission and a mode, where `mark` asks), and the compiler
refuses a traced reference wherever a collector could not find it — behind an
`Rc` or `Uni` owner, in a global, in raw memory placed by `mem.writeRaw` (an
arena's, a pool's, a collection's), and, in a traced value, beside a borrow.
The traced references on the stack are its **roots**: every function holding
one links a frame of them (its locals, parameters and temporaries holding one)
into a chain that `mem.traceRoots` walks, handing each to its region's `mark`.
A reference into an `ActorLocal` region is no root: its collector runs between
one actor's messages and finds it from the actor's state.
Every allocation, `Gc[mut, Node](1)`, runs in one order: the value
init's arguments, `alloc` (memory only), the region's `init` filling the
header in place, a dynamic permission's `init`, the value's `init` filling
the value in place, and the reference moved to its destination. In a traced
region the new block is rooted as soon as `alloc` returns, before anything
else runs, and its value zeroed when its type holds traced references, so a
collection step inside an `init`'s own allocations finds the block through
its root, reads its fields as null or filled, and a store into it takes the
write barrier as any store through a reference does. A traced
region may also declare a **`writeBarrier`**: the compiler then hands it each
of its references stored into memory that is not a local — through any
reference, a borrow's included — as the store happens, keyed on what was
stored, never on where it went, which a borrow could not say; stores into
locals get none, since a collector traces the stacks again before it ends a
mark. No more of the protocol below is built: no read barrier, no weak
reference kind, and no region with global state. Of the strategies that motivate the whole
design, a tracing collector is written as library code, incremental: the
`collector` package's region ref `Gc` (`Gc[mut, T](...)`), Acorn's tri-colour
mark and sweep over those roots and the type records' traces, a step at a
time inside allocations once the heap passes its trigger (and whole on
`gc.collect()`), its `writeBarrier` shading what a store puts into an object
it has marked, with Lua's separation of finalizers, which run a collection
before their objects are freed; and, chosen by `gc.setGenerational`, Acorn's
generational mode, whose minor collections mark and sweep only the young
objects, the barrier on between collections (keyed on the value, it keeps
every young object stored into the heap through the next minor collection).
That collector is single threaded, for use outside actors, and discouraged: it is
likely to be replaced, and nothing else in the packages depends on it. An actor has a
collector of its own, the `actors` package's region `ActorGc`, which declares
`ActorLocal` beside `Traced` (its references stay in one actor, so they may be
made and held in an actor's methods where any other traced region's are
refused): a copying collector run between the actor's messages, when the roots
are the actor's state and the records its `await`s have parked, with a non-moving
space for large objects and a final list for the values that need finalizing; no
barrier and no stack scan. `new self[T](...)` allocates in it: the actor's state
has an `allocRegion` method giving it, and a value whose type has one *leads to* a
region, so `new x[T](...)` is `x.allocRegion().alloc(T(...))`. The permission is an
axis of its own, written in the brackets, and a region says which it lends by the
methods it declares: `alloc` for `mut` (or none written), `allocImm` for `imm`, so
`new self[imm, T](...)` makes a read-only value, and an arena, with no `allocImm`,
lends only `mut`.
The arena and the pool are written only as library values: the
`arena` package's `Arena`, a dynamic region allocated into by a call on the
value (`a.alloc(v)`, or `new a[T](...)`, which is that call: the arena value in
the head, not a `new` allocation through a region ref). It is also a region a
growable collection draws its block from: its first field is a `*MemRegion`
(allocate bumps, resize grows the last block in place or copies and abandons
the old one, release does nothing), so a collection made in it with
`new a[T](...)` lives wholly in it. It finalizes
each value through the finalizer in its type's record
(`mem.typeRecord[T]().finalize`) when it dies, newest first; nothing yet
pairs a reference with its arena's lifetime. Held in a local, an `Arena` is the
**scratch arena**: `alloc` returns a borrow of that local, so the borrow rules
are its whole safety, with their gaps (below, "Where each rule is enforced").
An arena reads what it holds only when it dies, so a value stored in it must
outlive it only if its finalizer, or that of anything it owns, can read a
borrow it holds (`itypeDropReadsBorrow`, which answers yes for a type it cannot
see all of); any other value is no store, and the borrow `alloc` returns
carries what the value held. A function handed `ar: &'a mut Arena` and
something else of `'a` may fill a node of the arena with it, and its caller
answers for the call as for a store into the arena.
The `pools` package's `GenPool[T]` is a generational pool: `add` returns a
`Handle`, a cell's index and generation, which owns nothing and is checked
against the cell each time it is used, through the pool value — `borrow` answers
an `Option` of a borrow, `None` once the value is removed. The borrow inside
that `Option` carries the pool's loan wherever it goes, and `GenPool` is
`ShapeChanging`, so an `add` or `remove` while the borrow is used is refused
(error 1168, or 1339 through a shared path); and no invariant lifetime yet pairs
a `Handle` with its own pool, so one used with another pool of its type is
merely bounds- and generation-checked there. `DensePool[T]` has the same
handle and keeps its values in contiguous rows (a removal moves the last row into
the hole), and `IdPool` hands out bare `u32` ids with no values and no
generation. `RcPool` and `UniPool` are not built. The older `pool` package
(`Pool[T]`, `Ref[T]`) is still built but is going; see the manual's
[Pools](../manual/mem-pools.html) for what a program can rely on today.
A third region ref is a library package too: `rcweak`'s `Rcw`, reference
counting whose header also counts weak references. A weak reference is no
reference kind but an ordinary struct, `Weak[T]`, holding the header's address
and reaching the value only by making a counted `Rcw[mut, T]` owner, in an
`Option` (`upgrade`) or checked first (`alive`, `strong`). Its value dies at
its last strong owner, and its memory is freed at its last weak reference:
death and freeing separate, with the compiler told nothing new. The owner an
`upgrade` hands back in a `Some` is released when the `Option` goes, as what any
enum holds is.

The argument is in *Memory Managed Your Way* (`conesite/public/memory.html`) and
`c:/src/progling/content/post/gradual-memory-management.md`. The origin is
concrete: a 17ms frame budget for realtime 3D.

**The division of labour is one sentence**: *regions and lifetimes ensure
memory safety; permissions ensure data race safety.* Mechanically that is
**three independent axes on one reference type**: a region, a permission, and a
value type. This note is what each means, which
combinations are legal, and what each infects.
[references](../../compiler/c/doc/nodes/references.md) is the node that carries it,
[Flow Analysis](../../compiler/c/doc/phases/flow.md) is what enforces the parts that are enforced,
and [Generation](../../compiler/c/doc/phases/generation.md) is what it lowers to.

The reference manual gives this subject nine chapters. Read this first if you
want the shape before the detail.

*Provenance: read from source; the lowerings and the permission table were
measured.*

## Vocabulary — [Jon 26 Sep]

- **Region**: the part of memory managed by that region's management
  protocols. **Every point in memory is managed by exactly one region.** The
  **global region** is memory the linker sets up; the **local region** is a
  thread's stack, one per thread; every other region is memory owned and
  managed by the region that allocated it.
- **Regions nest.** Uniqueness holds one level at a time: each piece of memory
  has exactly one *immediate* manager, and managers stack — an `Rc` allocation
  holds a `List`'s block, and inside that block the `List` manages its
  elements.
- **Static region**: its state and its lifetime are global; a module manages
  the state (a tracing collector's heap, say).
- **Dynamic region**: its state is a value, allocated dynamically on the heap
  or held locally (a thread's stack is itself carved from free memory), and the
  region lives as long as that value does — an arena, a pool, a collection.
- **Region ref**: the struct declaring the built-in trait `RegionRef` — the
  header a region puts in front of each value it manages, whose methods the
  compiler calls at each reference event. It is what `Rc` names; the region is
  the module (or, for a dynamic region, the value) behind it. Never "a region is
  a struct".
- **The dance**: the region decides *when* a value dies; the compiler, which
  alone knows the value's type, runs the death — the value's `final`, then its
  fields' finalizers, then the owners its fields hold, then `free`.

## Principles — [derived]

⚠ **The premise above is the author's and is quoted. These four are read from
source**, and what is unchecked is the claim that they are ruling positions
rather than the present arrangement.

1. **Three axes, independently chosen.** `Rc[mut, Point]` names a region, a
   permission and a value type, and each is a separate decision. ▸ **Forbids**
   the fused capability of Pony or the welded aliasing-mutability-lifetime of
   Rust. **This is the principle most "Cone cannot express X" claims dissolve
   against**, and it is why an error at one axis is fixable at that axis —
   locality [Expressiveness and Attention](expressiveness-and-attention.md)
   depends on.
2. **A region ref is an ordinary struct**, not a compiler concept: one declaring the
   built-in trait `RegionRef`, whose methods the compiler calls at each
   reference event and whose absent methods say what it does. ▸ **Settles**
   that a new strategy is library work, not compiler work.
3. **A permission is a set of capability bits**, not a keyword the compiler
   special-cases. What a permission permits is data. ▸ **Forbids** a fixed
   permission vocabulary, and **settles** that adding one is a table entry.
4. **Move-ness is derived, never declared, on a reference.** It falls out of the
   permission and the region. ▸ **Forbids** a `move` annotation on a reference
   type, and **settles** that move semantics can never disagree with the axes
   that produced them.

## The axes

### Region — which memory management strategy this object uses

A region is **a library package implementing a strategy**, not a compiler
concept. It is named at each allocation site, so the choice is per-object and
lexically visible:

```cone
let person = Uni[Person]("Tako")     // single-owner: freed when the owner drops
let shared = Rc[Person]("Tako")     // counted: freed at zero
```

| Region | Is | Strategy |
| --- | --- | --- |
| `borrowRef` | a sentinel node, not a struct — the default for `&` | none; a borrow owns nothing |
| `Uni` | `struct Uni is RegionRef, Move` in the core package, `packages/core/src/core.cone`: no fields, `alloc` and `free`, no `aliasRef` | single owner frees |
| `Rc` | `struct Rc is RegionRef { cnt: usize }` in the core package, with `init`, `aliasRef` and `dealiasRef` too | reference counting |
| `Rcw` | `struct Rcw is RegionRef { strong: usize; weak: usize }` in the `rcweak` package, `packages/rcweak/src/rcweak.cone`; its `free` gives back one weak count, and the last one frees | reference counting with weak references (`Weak[T]`, a struct) |
| user-defined | any struct declaring `is RegionRef` | whatever its methods do |

**`Uni` and `Rc` are Cone source, not built into the compiler**, and nothing in
the compiler names either. Each method is optional, and an absent one's
operation does not happen: without `aliasRef` a copy of a reference calls nothing;
`dealiasRef` answers whether the owner that went was the last, and without it an
owner's going asks nothing; `free` gives the memory back. **One owner per value
is declared, not read off a missing method** [Jon 26 Sep]: a region ref
declaring the built-in trait `Move`, as `Uni` does, has its copies moved and
every owner's going is the value's death. One declaring neither `Move` nor
`aliasRef` shares its references for nothing, and with no `dealiasRef` either its
owners' going does nothing at all — the compiler never frees such a value, the
region owning death in its own loop: a tracing collector's or an arena's shape. **The region decides when a value dies; the compiler runs the death**,
because only it knows the value's type: the value's finalizer (its `final`,
then its finalizing fields'), then the owners its fields hold, then `free` —
the order a value on the stack is finalized in. A value moved out through its
sole owner leaves that owner **hollow**: its memory is still freed, but nothing
that moved is finalized there. The whole value moves, never a field of it:
nothing moves out of a field, so no value dies with a hole in it
(`doc/manual/rec-moves.html`). The compiler checks the methods' shapes where the struct is declared,
refusing only contradictions — `Move` with `aliasRef`, `Move` with `Traced` — and
a `Traced` region without its `mark` (or with a `writeBarrier` of another
shape); and the test corpus
declares regions of its own that get every call `Rc` and `Uni` get
([What a region is](../../compiler/c/doc/nodes/module.md)).

**But the intended shape is much larger than that.** A region is meant to be a
*module* containing the region annotation type, the region's global state, and
its API — where the annotation is "effectively a special-purpose trait"
declaring bookkeeping fields plus a protocol of methods: `alloc`, `init`,
`_alias`, `_dealias`, `_free`, `_readBarrier`/`_writeBarrier`, `isAlive`,
`weak`, `drop` — and attributes such as `@move` and `traced` that the compiler
keys off. ⚠ **[differs: of that protocol `alloc`, `init`, `aliasRef`, `dealiasRef`,
`free` and `writeBarrier` are built, spelled without the underscore (the
barrier a traced region's alone, handed only what was stored), `mark`,
which a traced region's trace calls, and `visit`, which a trace calls to ask whether
it has reached an object before (`Rc` declares it in `core.cone`); the annotation is a struct, not a module; and what the
compiler keys off is a trait, not an attribute: `Move`, `Traced` and
`ThreadSafe`, the three built so far]** A trait is a fact other code may ask about or
constrain on; an attribute is an instruction about representation or linkage
that nothing asks about [Jon 26 Sep], and a region ref's capabilities are the
first kind.

**The compiler's intended role is choreography, not ownership**: "it is the
compiler's job to choreograph how operations on references invoke
programmer-defined methods in the regions and permissions they specify." A
reading of the source that treats region handling as a fixed compiler feature —
or as an optimization the compiler chooses — inverts the design. **The
programmer picks the strategy; the compiler makes it safe and cheap.**

**Borrowed references are meant to be the common case, and they are how the
overhead comes back off.** "The more your program uses borrowed references,
instead of region references, the faster and more flexible it becomes." They are
also what makes a library region-polymorphic: a borrow has *forgotten* which
region its object came from, so it can be passed to any package. A region-managed
reference costs whatever its strategy costs; converting most uses to borrows
removes that cost, and because a borrow can point *into* a larger structure it
also enables the inlined, cache-friendly layouts that motivate choosing a
strategy in the first place. That is why region coercion is one-directional:
anything coerces **to** `borrowRef`, and never between two owning regions.

### Permission — what may be done through this reference

**Two different things are easy to confuse.** A reference *type* carries a
permission, and a *declaration* — a field, a local, a parameter or a global —
carries a word, `let` or `var`, that says only whether its name may be given a new
value (the compiler holds it as the `imm` or `mut` permission, the two that say
that). They are written in different places, parsed by different
functions, admit different vocabularies, and answer different questions:

| | reference permission | declaration word |
| --- | --- | --- |
| Written | inside a type: `&mut Point`, `Rc[ro, T]` | before a name: `var x: i32` |
| Parsed by | `parsePerm`, inside `parseType` | `parseDclWord` |
| Vocabulary | all six below | `let` and `var`, nothing else |
| Answers | read, write, alias, share — and move-ness | may this storage's value change |
| Default | `ro` borrowed, `uni` owning, `opaq` for a function | `let` on a variable, `var` on a field |

**Why they differ is the reason the rest of this note exists.** A declaration
names one storage location that only it owns, so the aliasing and sharing
distinctions have nothing to bite on: what is left to choose is whether the value
may change. A reference is by definition a *second* way to reach something, which
is where the other axes start to matter.

Two consequences worth knowing:

- **A declaration word is not part of a function's signature.**
  `fnSigMatches` compares each parameter's *type* and nothing else, so
  `fn f(var n: i32)` and `fn f(n: i32)` are one signature and a caller cannot tell
  them apart. What a caller does see is the permission on a reference
  parameter's *type* — a different thing in the same sentence, which is what
  makes a parameter's own word as private to the body as a local's.
- **They compose by taking the minimum, for the one bit that is enforced.**
  `iexpGetLvalInfo` walks an lval to its variable, adopting a reference's
  permission wherever one is crossed and downgrading on a field's. So a `var`
  field is not writable through a `let` variable or a `&` reference, and a `let`
  field is not writable through a `&mut` one. That is the write half of what
  `doc/manual/guide-structs.html` calls *viewpoint adaptation*, and it is the half that
  exists, with one rule from the sharing side: a `&uni` field, array element or
  tuple element is seen only through `uni` references or a holder held by value
  (`ErrorUniShared`). The rest of
  adaptation over the sharing bits is unimplemented because those bits are read
  nowhere.

The six below are the reference vocabulary. A declaration uses two of them.

Six permissions, each a bit set:

| | `MayRead` | `MayWrite` | `MayAlias` | `MayAliasWrite` | `RaceSafe` | `MayIntRefSum` | `IsLockless` |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `uni` | ● | ● | | | ● | ● | ● |
| `mut` | ● | ● | ● | ● | | | ● |
| `imm` | ● | | ● | | ● | ● | ● |
| `ro` | ● | | ● | | | | ● |
| `mut1` | ● | ● | ● | | | ● | ● |
| `opaq` | | | | | | | |

**`mut1` is checked as `mut` for now, pending its design.** Its row is what the table
holds, but every question "may another name write?" reads `MayAliasWrite` and
`MayIntRefSum` through `permWriterFlags`, which answers for `mut1` with `mut`'s
flags: a `mut1` reference may be copied, and a copy writes. Coercion is still
`mut1`'s own.

**`uni` is the interesting one, and it is not `&mut`.** It permits reading and
writing but **not aliasing** — and lacking `MayAlias` is precisely what makes a
reference carrying it a move type. It is the default for a managed reference
type whose permission is left out, `Rc[Node]`, and so for an allocation of
one, `Rc[Node](1)`, which is why owning references move by default.

`opaq` permits nothing, which makes it the safe default where the value type is
not concrete.

**That table is the implementation's vocabulary, and it is not the author's.**
The design writing names `uni`, `imm`, `mut`, `mutex`, `mutex1`, `atomic`,
`const` and `opaq` — where `const` is what the code calls `ro`, and the
`atomic` permission is unimplemented. Do not assume `mut1` in the code is the
writing's `mutex1`: it carries `IsLockless`, so it is probably not. **Say which
vocabulary you are using.**

**The lock permissions are types, not entries in that table.** A lock
permission is a library struct declaring the built-in trait `LockPermission`,
named as a type is, its first letter alone capitalized: `Mutex` and `Rwlock`
(the sync package's, on `Arc`) and `Rwcell` (core's, on `Rc`), written where a
static permission would be, `Arc[Mutex, T]`. Its value is the lock, in each
allocation's header between the region's part and the value. The reference
copies, counts and (for a lock for threads) crosses threads, but reaches
nothing; a borrow through it takes the lock, waiting for a lock for threads,
panicking for `Rwcell`, and the borrow's last use gives it back: the end of its
statement, or, where a local's initializer made it, the last use of the local
(or of what holds the borrow on) on each path. What is built
and what is not is `doc/manual/conc-locks.html`; how,
[references](../../compiler/c/doc/nodes/references.md), "Lock permissions".

The permissions are meant to be the *race-safe strategies* — the programmer
picks a reference's constraint by annotating it. `uni` is described as "the
universal donor", a solo mutable traveller able to move between scopes and
threads; `opaq` as the universal receiver. Transitions are irreversible under a
move, but **temporary and reversible when done by borrowing** — which is how a
`uni` reference is recovered after being lent out.

**Only four of the seven bits are consulted today.** `MayWrite` gates assignment,
swap and a field write; `MayRead` gates a read through a reference — a
dereference, an index, or a field of a virtual reference — and feeds the
variance rule below; `MayAlias` decides move-ness; `RaceSafe` decides, with the
region's `ThreadSafe`, whether an owner that may be aliased crosses threads (the
thread check, `Sendable`); a lock permission answers with `MayAlias` and,
where it is for threads, `RaceSafe`, and nothing else, which is what keeps its
reference from its value. `MayAliasWrite`, `MayIntRefSum` and `IsLockless` are
populated and read nowhere. That is not a judgement on the design — it is that
the rest of the concurrency half is unbuilt, and those are the bits it would
consult. One consequence is worth stating outright: **`imm` and `ro` differ
only in what may cross threads** (an `Arc[imm, T]` owner may, an `Arc[ro, T]` one may
not; no borrow may) and in `MayIntRefSum`. See [Safety](safety.md).

The coercion lattice (`permMatches`) is small: `uni` coerces down to `ro`,
`mut`, `imm` or `mut1`; anything readable coerces up to `ro`; `opaq` accepts
everything. It returns only "yes" or "no" — there is no partial ordering with a
conversion.

### Value type — what is pointed at

Ordinary, with one consequence worth stating: **a reference answers its own size
and never consults its target**, which is what makes recursive types
expressible. `struct S { next: &S }` is legal because `&S` never asks `S`
anything.

## What composes out of the axes

**Move-ness.** `refAdoptInfections` is the whole rule: a reference is a move
type **when its permission lacks `MayAlias`, or its region is itself a move
type**. `Uni` declares `is Move`, which makes it one, so every `Uni` reference moves; `Rc` with the
default `uni` moves too, on a region that counts. That one sentence explains why
an `Rc[Node]` moves while an `Rc[mut, Node]` copies.

**Variance is keyed on the permission**, not on the reference kind:

| Target permission | Variance in the value type |
| --- | --- |
| `MayRead` only (`ro`, `imm`) | covariant |
| neither bit (`opaq`) | covariant |
| `MayWrite` only | contravariant |
| both (`mut`, `uni`, `mut1`) | **invariant** |

So `&mut T` is invariant in `T` and `&ro T` is covariant — the opposite of the
intuition that a mutable reference is "more capable" and therefore more
permissive. A virtual reference follows the same rule for the fields a trait
requires: a view that may write (`&<mut`, `&<uni`, `Uni[Trait]`) sees each field
at exactly the trait's type, because a store through the trait writes a value of
that type, while a read-only one may see a narrower field (a `Shape.Circle` as the
`Shape` the trait asks for).

**Covariance does not turn a move type behind a reference into a copy type.**
A read through the reference copies what it holds when that is a copy type, so
a borrow of a sole owner may not be seen as a borrow of a shared one:
`&Rc[mut, T]` from `&Rc[T]` would copy a second, writable owner out of a value
`uni` promised unique. The permission lattice still lets `uni` coerce down
where the owner itself is moved. A single owner has no shared view to be
seen as: `mut` is shared mutable and a `Move` region shares nothing, so `Uni[mut, T]`
is refused where it is written (`ErrorSoleOwnerMut`), while `Uni[imm, T]` stays, a
promise that the value never changes.

**Lifetime is a `uint16_t` scope depth** on the reference's *type*: 0 global, 1
parameter, 2+ a local. Two questions are kept apart here. **Instancing:** a
generic gets one instance for every lifetime, because a lifetime changes no
generated code (Rust erases lifetimes before code generation for the same
reason). That is right, and so is ignoring other things that do not change the
code. **The type:** a lifetime is part of what the checker knows about a value,
and it must stay in the type. Today `refIsSame` ignores it, and `refFindSuper`
drops it where two references' pointees join at a base trait (two differing
only in permission keep the shorter), which removes it from the type and not
only from instancing. That is a gap ("Where it is not yet enforced", below). How long a borrow *freezes* its source is a different question, and is not
in the type at all: flow's loan walk records which loans each local may hold,
per path, and a borrow's source stays frozen until the last use of whatever
holds its loan, which for a borrow stored through a parameter is the caller,
after the function returns ([Flow Analysis](../../compiler/c/doc/phases/flow.md),
"The loan walk"). A closure lent beside `self` is refused only when something it
captured could hold a borrow of what was lent (a captured `List[&str]` can; a
captured `&mut u32` counter, or `&Font` and `&mut Atlas`, cannot), not because
the type of a capture is one that `self` happens to reach. Named lifetimes — on a signature's references (`&'a T`), declared by a
struct and named on its uses (`struct Cursor['a]`, `Cursor['a]`), ordered by a
`where` clause (`'a >= 'b`) — divide the caller band by identity within one
signature, never by a number: the loan walk keeps a caller loan per part of
what a parameter lends, a struct's lifetimes one by one, and compares the
parts' names (Flow Analysis, "Named lifetimes", "Slots"). A name, like the
scope, is never instanced. What these
mechanisms must add up to, and where they do not yet, is the next section,
"Lifetimes: one invariant, checked from both sides of a call".

**That integer is a placeholder for a much larger design.** The intent is an
encoding of source variable, *invariance group*, and relative scope, forming a
partial order whose comparison can yield "no valid comparison is possible" —
built to carry first-class-region pairing as well as simple nesting. The
mechanism is credited to Cyclone's restricted-alias pointers plus the insight of
annotating a borrow with a *lifetime* rather than with an arena.

## Lifetimes: one invariant, checked from both sides of a call

**The invariant.** A reference is never used after what it refers to is gone.
Stated over places: whatever holds a borrow must not outlive the borrow's
referent. Every lifetime rule in Cone is this invariant, enforced at one site.
The scope-depth integer and the named lifetimes above are how it is
represented; this section is what they must add up to.

**Who can check it.**

1. **Inside one body**, the checker sees every local's scope, so it checks each
   store, return and move directly.
2. **Across a call**, neither side sees the other's body; what they share is the
   signature, so the signature is the contract. Lifetime names stand for the
   caller's lifetimes, which the callee cannot see, and a `where` clause
   (`'a >= 'b`) states how they are ordered. The body is checked using only what
   its signature states. Each caller is checked to satisfy the signature with the
   lifetimes it actually passes. This is ordinary modular checking, one function
   at a time (assume, then guarantee), and nothing else decides in place of
   either check.

**Consequences.**

- **A store.** Storing a borrow of lifetime `'v` into a place held for `'s`
  needs `'v >= 's`. When both come from the caller, the body can rely on that
  only if the signature states it: `where 'v >= 's`. The where clause is the
  requirement written down accurately. Naming the two with one
  lifetime (or eliding both, which is the same) is a choice the author makes: it
  is stricter than the requirement, because it forces every caller to pass equal
  lifetimes, and is right when the author wants that tie. The where clause is the
  form that leaves callers free.

  ```
  struct Host['h] { pub r: &'h Pt; }
  fn put(h: &mut Host['h], l: &'l mut List[Pt]) where 'l >= 'h { h.r = &l[0usize]; }
  ```

- **A view through a borrow field** (`self.text.slice(..)`) points into what
  the field borrows, which `self` does not own. It is a loan of that referent,
  not of `self`: writing a sibling field, or repointing the borrow field, frees
  and moves nothing viewed, whatever the sibling holds (`toks.push(word)`). A
  value that borrows from what it owns itself is the case that would break
  this, and it can be neither lent writably nor moved (below).
- **An element reference** (`stack[i]`, `&mut stack[i]`, the list's `[]` and
  `&[]`) points into the list, and, near, that is all the call adds: the borrow
  lends the list's storage, and what the elements hold stays what they hold.
  Each reference layer's lifetime governs only what is read through it, so a
  method called on the element whose signature names the element's own lifetime
  (`stack[i].next()` returning `Option[&'a T]`) hands back what the element
  holds, which the list's storage does not move, and the result is not tied to
  the list: it may be returned, held across a push of the list, and stepped
  through `self` in a method, as the same receiver in a local or in a field of
  a local is. The compiler reads it so for index calls returning a borrowed
  reference, where the call cannot have stored a loan of the receiver through
  another argument; a signature naming no lifetime, or the receiver's own,
  still ties the result to the list, and a borrow held across a `pop` and a
  `push` stays refused (Question 58, per-function summaries). Row 1153;
  `compiler/c/doc/phases/flow.md`, "An element reference's loans".
- **A return** is a store into the caller's result. The signature names which
  input the result borrows from, and the caller may hold the result no longer
  than that input (decided 5 Nov: lifetimes on the inputs, and the return says
  which one).
- **`self` and fields.** A struct that holds a borrow names its lifetime
  (`Cursor['a]`). A store into a field through `self` is a store like any other,
  so its relation to the stored value's lifetime is part of the method's
  signature.
- **A generic `T`.** A `T` that holds borrows carries their lifetime in its
  type. Instancing ignores it, and the type keeps it. Storing a `T` into a
  holder is a store like any other: what the `T` borrows must live at least as
  long as the holder. So a generic signature that stores a `T` names the
  lifetime the `T` carries and states the ordering. `'b + T` reads "a `T` whose
  borrows live at least `'b`" (Jon's sketch, 9 Nov; spelling open):

  ```
  fn push(self: &mut List['a + T], value: 'b + T) where 'b >= 'a
  fn alloc(self: &mut Arena['a], value: 'b + T) where 'b >= 'a
  ```

  A container's push and an arena's alloc are the same store.
- **Moving a holder.** Moving a value that holds borrows moves the holder, which
  changes how long the borrows it holds must last. So either the holder's type
  carries the bound wherever it goes (a struct's lifetime parameter), or the
  holder cannot move (a fixed place). A value that borrows from a part of what it
  owns itself (`s.held = s.buf.view()`) is the case where the holder cannot move:
  `var t = s`, a by-value argument or a store of it is refused (`loanSelfMoved`),
  as lending it writably (`&mut s`) already was.
- **A call the checker cannot see into** (a method of a trait object, a closure or
  function value called, code it cannot read) is assumed to reshape whatever a
  shared owner (`Rc[mut, ..]`, `Arc[mut, ..]`), a raw pointer or a global reaches,
  and a live view into such a value across it is refused: prove-or-refuse (row
  1707). A view into a list or enum held through a shared owner is allowed only
  while the checker can prove nothing reshapes it; where it cannot, it refuses,
  and the author copies out what is needed first, or holds the data once (`&uni`
  or one owner). A read-only `&<Trait`, the receiver or
  one passed in beside such a view, is asked as a writable one, since the method may hold
  a second `Rc` of the owner and store over it. A trait object that is the
  receiver lent as its own owner's, and holds the way back to it (row 968), is asked as
  a lent owner it may replace: code that calls a `Uni[Trait]` or `Uni[fn]` it holds
  proves the one holder from the owner down, by `&uni` on each method that reaches it. The
  `self` of an async generator's body is no shared path to its own locals (only the body
  reaches the frame). A view that comes out of a call through a trait object has no known container,
  and is refused across a later call made through a reference to the same trait
  (a call made on the view itself, as `Error.report` makes on each cause, is not
  asked). Under `opaq` or a lock nothing is followed, as before. A call the checker
  can see keeps what it proves (the callee's own summary, and a `+ ShapeKeeping`
  mark where the checker verified it). Not yet closed: a function value or a
  read-only held virtual that stores into a global (rows 1105, 1106, 1125), which
  need the marker's inference to count such calls without refusing every program
  that has a trace or region hook.
- **Arenas** are holders. The borrow of an arena may be shorter than the arena,
  and what is stored inside must outlive the arena, or at least what its
  finalizers read (two lifetimes, handle and insides, 7 Nov; only a finalizer
  reads at the arena's death, 6 Nov). `Arena`'s type carries no lifetime and an
  `Arena` can move, so moving one breaks the invariant (Bug 76). Which of the two
  ways above closes it is open, and Jon's. An arena's death also *writes*: each
  `final` it runs may reshape a collection a view is held into. The compiler asks it
  of every type the program allocates into any arena (the reshape rule as written,
  applied to what the death really runs; a record kept program-wide, which can only
  refuse more); `phases/flow.md` says how. A type a separately compiled package
  allocates into an arena joins that record through its include file (`@arenaheld`).
  The same holds at a call: a value that owns an arena, handed to a call by value, is where
  the arena may die, so the call is asked as a death when the callee's summary says the
  parameter dies there (a callee the program cannot read is refused).
- **Elision is one explicit name, then the normal rules.** An elided signature
  means exactly what it would mean with one explicit lifetime name, otherwise
  unused, written on every unannotated borrow (Jon 11 Nov: the elided form is
  first turned into an explicit lifetime, and then the normal lifetime rules
  apply). So an elided store between two parameters ties their lifetimes: it is
  legal, and every caller is held to the tie, passing lifetimes that satisfy it.
  A callee that wants the store flexible, with the lifetimes not forced equal,
  names them apart and writes the where clause. Nothing about elision forbids a
  store.
- **A closure's lifetimes** are the ones its author wrote, plus one each for what the
  compiler adds (row 1736; Jon 24 Dec, never stricter than Rust on safety). The
  one-name elision above is for the borrows the author wrote. A closure's hidden
  `self` and its captures are the compiler's, so each has a lifetime of its own, and
  the closure's `()` is an ordinary signature that names them: callers, generics and
  trait references read what the result borrows from there, and there is no second
  rule for closures. This applies where a written parameter and the result both hold
  a borrow and nothing is named; a closure given no borrow, or returning none, is
  elided as before, `self` and all (a closure may then lend what it keeps, or
  needs its caller held for a store into a parameter's twin). Which captures the
  result can come from, and which captures a parameter or another capture is stored
  into, are found by trying the body under candidate `where` orders, as the
  captures' permissions are. So `map(fn(x: &P) &i64 { &x.n })` keeps its results,
  a captured number only read ties nothing, and a result that can be part of a
  captured value is held to it. A borrow of what the closure *keeps* (its state
  list) is not one the signature can say: it is refused in the body, and is written
  by hand as a struct whose `()` names the lifetime, as Rust also requires:

  ```
  struct Kept {
    held: i64;
    fn `()`(self: &, x: &P) &i64 { if x.n > 3i64 { &x.n } else { &self.held } }
  }
  ```

  Rust refuses to return a borrow of a variable captured `&mut`; Cone's `mut` is
  shared by design, so a plain value so captured may be lent, and what can change
  shape stays refused (a `push` while a borrow into the list is live). **Not yet:**
  a closure that stores its argument into a capture cannot go through an iterator
  adapter such as `map`: the adapter's body is refused (1085), as it is for a
  hand-written callable that does the same, since a trait's default method does not
  take `Self` as bounded by its trait.
- **Raw pointers** carry no lifetime. A reference made from one is outside both
  checks, and `trust` vouches for it. A *store* through one is checked, by the
  place's type, as Rust does (Jon, 18 Nov 2026): the holder is what the pointer
  points at, wherever the pointer is held (a parameter, a local, a field, another
  pointer, a call's result), and a type that names no lifetime (`*Cell`) is read as
  global. A borrow stored there must be global too, or the store is refused (1013).
- **A reference has the global lifetime when what it refers to is known at compile
  time to exist for the whole program** (Jon, 19 Nov 2026; design principles, §7).
  Globals and a statically compiled program's functions have that, so a `&fn` is
  global wherever it came from (a parameter, a local, a field, a call's result), and
  may be stored anywhere, including through a raw pointer. A closure reference
  (`&<fn`) borrows a closure the caller owns, so it keeps the lifetime its path
  gives it. Code made at run time (parsed into memory and later freed) will not have
  that guarantee, and will need a lifetime when Cone can express one.

**Where it is not yet enforced** (each a check against the contract that does
not happen today):

- Bug 76: an `Arena` can be moved while it holds borrows.
- A call of another module's function handed a borrow of this module's `var` global is
  asked whether the callee may store over the global by name only when the same call is
  also handed something callable (a function value, a closure, a virtual reference). The
  callee's body was checked without this module's globals, so a view it holds across a call
  that reaches the global through a function reference *it holds itself* (an allocator
  region's function, the panic hook, a callback in a struct field) is not asked: a hook that
  writes the global by name, called by a callee that is handed the borrow alone, is accepted
  (`collection_global_handed_nocallable`). Closed by row 1160 (per-argument summaries of
  global writes).
- Lifetimes are dropped from types when types are compared (`refIsSame`;
  `refFindSuper` keeps the join's band and a shared name, as `refPermJoin`
  does). Row 1409 (R2) closes the generic half: every type parameter's borrows
  take one name of their own in an instance (`'+T`, `T + 'a` ordering it), a trait
  bound ties it to the trait's arguments, and whether an item borrows its cursor is
  asked once per instance. A closure's result borrows what its signature says
  (row 1736, "A closure's lifetimes" above), and an instance is one per type argument, never
  per lifetime. Row 1410 (R3) makes a generic struct's or enum's type parameters
  implicit slots of its loans (literals, field stores, reads, `case let Err(e)`);
  a type mixing a declared lifetime with a type parameter (`Cursor['a, T]`) is still
  not tagged by slot. Row 1411 (R4) tags a call's result by slot through the
  signature (each slot takes the arguments whose lifetimes flow to its type
  argument's), and keeps a `&mut` argument's tags where the signature names the
  slots apart.

## The kinds of reference, and what each is for

| Written | Kind | Runtime |
| --- | --- | --- |
| `&T` | borrowed — points at something someone else owns | `T*` |
| `Region[perm, T]` | owning — the region releases it | `T*`, pointing **past** a header |
| `&Array[T]` | slice — the borrow of the body `Array[T]`, a run of elements | `{T*, usize}` |
| `&<Trait` | virtual — dispatches through a vtable | `{i8*, Vtable*}` |
| `&str`, `Region[perm, str]`, `Region[perm, Array[T]]` | to a body whose length it carries — borrowed or owning | `{T*, usize}`, the owner pointing **past** its header |

**Every reference is thin or fat by its target.** A target whose size is known
at compile time (`Sized`) is reached by one pointer, in every region and for a
borrow. A target whose size is not known there, but which a reference to it can
carry (`DynSized`), is reached by a pointer and the missing information: a
trait's reference carries a vtable, which holds the size of what it points at,
and a body such as `str` or `Array[T]` a count of its elements. A type declared `@opaque`, and
an `@unsized` enum, are neither: their references are thin and tell nothing of
the size. `Sized` and `DynSized` are markers the compiler grants from the type,
asked by a constraint (`where T is DynSized`).

**A body whose length a reference carries has no size to hold.** `str` is never
a local, a field or a parameter, only the target of a reference; so is
`Array[T]`, the body of a run-time length, whose borrow is the slice. It is allocated
by copying a borrow of one, `Uni[str](view)`, as long as the view, into the
memory the region gives. Each owner carries its own count, which is right
because the body never grows: a growable one would need a count every holder
sees, and keeps it (`List`, below).

**`str` never changes, and says so.** It declares the marker `Immutable`, which a
type declares and the compiler never grants. A reference to a type declaring it,
written with no permission, is `imm` (`&str` is `&imm str`, `Rc[str]` is
`Rc[imm, str]` and copies), and the permissions that write through a shared path
(`mut`, `mut1`, a lock permission) are refused on it. The two effects are kept
apart: the default stays whatever the ban later allows, so code never changes
meaning when a unique `str` is given length-preserving methods. Any struct may
declare it.

**A slice is the borrow of `Array[T]`, and an array that is owned is not an
array reference.** A statically sized array is reached by a thin reference with
its size in the type; an array whose length is chosen at run time and never
changes is the body `Array[T]`, owned by a fat reference in any region
(`Uni[Array[T]]`, `Rc[Array[T]]`), one hop; and one that may grow is a
collection, a `List`, shared as a managed reference to it, `Rc[List[T]]`: a
length carried in each fat pointer works against sharing a growable array,
where every holder needs the one count the list keeps. Sharing costs a second
block and a second hop; a list held in a local is used directly, lends its
elements as the slice, and `freeze()` moves its block into a `Uni[Array[T]]`.

**A virtual reference is reborrowed, never dereferenced** (ruled 1 Nov 2026, built
23 Nov). `&uni *v`, `&mut *v` and `&*v` on a virtual reference, or on the owner of an owning
one, are a borrowed virtual reference over the same (data, vtable) pair with the borrow's
permission, bounded by `v`'s own (the lifetime and freezing rules are a plain reborrow's); a bare
`*v` and `&mut a` on an owner stay refused, as for a plain owner.

Three of the five are fat pointers, and **the first two are indistinguishable at
runtime** — region and permission are entirely compile-time. That is the single
fact most likely to mislead when reading generated IR.

An owning reference points at the payload of a `{region, perm, value}` header,
so the allocation base is *behind* the pointer. See
[Generation](../../compiler/c/doc/phases/generation.md), "The allocation header".

## Where each rule is enforced

Worth having in one place, because it is spread across three phases and one
gap:

| Rule | Enforced by | Phase |
| --- | --- | --- |
| region must be a struct declaring `is RegionRef` | `refRegionCheck` | type check |
| a region's methods have the shapes the compiler calls, and `Move` is not contradicted by an `aliasRef` or `Traced`; a `Traced` region has `mark` | `regionRefCheck`, at the declaration | type check |
| a traced reference is held only where a collector finds it: not behind an untraced region's owner, in a global, or in raw memory; and a traced value holds no borrow, is reached by a single reference, and sits behind no permission taking room | `regionTracedCheckAll`, over what `regionTracedRefNote`, `regionTracedGlobalNote` and `regionTracedRawNote` noted | after type check |
| a region allocated from has `alloc` | `regionAllocTypeCheck` | type check |
| requested permission vs. the source's | `permMatches` in `borrowTypeCheck` | type check |
| value-type variance | `refMatches` and friends | type check |
| a sole owner behind a borrow is not seen as a shared one | `refHeldMoveSeenAsCopy`, from `refMatches` and `arrayRefMatchesRef` | type check |
| `mut` is not written on an owner of a `Move` region | `refSoleOwnerPermCheck`, from `refTypeCheck` and `refvirtTypeCheck` | type check |
| region coercion direction | `regionMatches` | type check |
| move-ness infection | `refAdoptInfections` | type check |
| may not write through this reference | `assignlvalrtype`, `swapFlow` | **flow** |
| a moved-out value may not be used | `nameuseFlow` | **flow** |
| a borrow may not outlive what it points at | `assignlvalrtype` and `swapFlow` (one check, `assignBorrowLifetimeCheck`), `returnFlowEscape`; the loan walk for what a call may store (`pwCallStores`) and for a variable that follows what it holds | **flow** |
| a store, and a call that may store, is checked from both sides of the signature: the body for what it stores, each caller for the lifetimes it passes | the contract in [Lifetimes: one invariant, checked from both sides of a call](#lifetimes-one-invariant-checked-from-both-sides-of-a-call); `pwStoreApart`, `loanStoredApart` (named signatures) and `pwCallStores` enforce part of it, and its gaps are listed there (Bug 76: a moving `Arena`) | **flow**, incomplete
| a call's returned borrow lives as long as the narrowest borrow it was handed | `fnCallFinalizeArgs`, on a reference node of the call's own — or on the borrowed elements of a tuple of its own, where the call returns several values | type check |
| freezing a borrow's source, and so aliasing of borrows: a borrow held in a local freezes its source until the borrow's last use (a `mut` borrow, an alias loan, only against what needs the source unique, and a change of shape) | the loan walk, `loanAccess` and `loanUse` (`ErrorFrozen`) | **flow**, for a borrow held in a local, bare or inside a struct, `Option`, array or list the local holds, one a call returned included (it borrows every argument; a `NoLoanMut` container only its life), and between a call's arguments (`loanFlightAccess`, a receiver two-phase) |

## Hazards

- **Owning and borrowed references are the same machine value.** Nothing at
  runtime distinguishes them; everything that does is erased before generation.
- **`uni` is not `&mut`.** Reaching for it as "the mutable one" gets move
  semantics you did not ask for.
- **`&mut T` is invariant.** Coming from a language where mutability implies
  more permissive subtyping, this is backwards.
- **A variable's lifetime is what it holds now, not its type.** A borrow is
  checked where it may leave the function — returned, stored into a global or
  through a reference, passed beside a `&mut` or `&uni` argument (a method's
  receiver included) to a place that can hold a borrow — bare, held in a
  field, an `Option` or an `Rc`, or held by a variable it was assigned to. A
  variable of the function may be given a shorter borrow than it was
  initialized with; kept past its source's block and used there, it is
  refused at the source's end, by freezing — see [Safety](safety.md).
- **The permission on a reference is not the permission on the binding.**
  `let fixed = &mut target` is a writable target through an unrebindable name.
- **`&[]x` on a non-array is legal** and yields a one-element slice.

## What lives elsewhere

- The node that carries all this: [references](../../compiler/c/doc/nodes/references.md)
- Moves, counting and release: [Flow Analysis](../../compiler/c/doc/phases/flow.md)
- Layout, fat pointers and the allocation header: [Generation](../../compiler/c/doc/phases/generation.md)
- What is promised versus what is checked: [Safety](safety.md)
