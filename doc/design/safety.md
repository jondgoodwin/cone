What Cone promises about memory and type safety, what the compiler actually
checks today, and the distance between the two.

**Read this before trusting any safety property.** The gap is large, and most of
it is invisible — an unenforced rule produces no diagnostic, so a clean compile
is not evidence the rule holds.

*Provenance: measured. Every "not checked" row below was confirmed by compiling
a program that violates it and observing no diagnostic; several are pinned by
test scenarios that assert the absence deliberately.*

## Principles

⚠ **1 and 2 are the author's stated position and are quoted. 3, 4 and 5 are
measured facts about the present state, not positions** — they belong here
because they rule what a reader may conclude from a clean compile, which is the
most consequential thing this note settles.

1. **The programmer is primarily responsible; the compiler is a teammate.** The
   stated position is that the compiler will never understand intended behaviour
   as well as the programmer, but brings "a rapid, disciplined rigor that
   fallible humans can never rival" — so the two working together is the point,
   not compiler omniscience.
2. **Safety and performance are not traded against each other.** The premise,
   following Rust, is that a smarter compiler identifies safety exposures
   "without sacrificing runtime performance and flexibility". What safety costs
   instead is **complexity** — reference semantics are more complex than pointer
   semantics precisely because of it, and the author says so plainly. ▸ **So the
   trade safety actually makes is against attention**, which is priced in
   [Expressiveness and Attention](expressiveness-and-attention.md), where the
   author's position is that Rust underprices exactly this cost. **Forbids** a
   safety mechanism paid for at runtime; **permits** one paid for in complexity,
   but requires the price to be named.
3. **A clean compile proves less than it looks like it proves.** Several rules
   the language documents are enforced nowhere.
4. **Where a rule is unenforced, the corpus records it by establishing the
   opposite** — a scenario that compiles a violation clean. So a scenario that
   starts failing may be one a fix correctly invalidated.
5. **The safe/unsafe boundary is not yet drawn.** `trust` is a keyword whose cover is
   recorded and reported, not yet refused, so the operations it gates are unguarded still.

## The scorecard

| Property | Checked? | Where, or why not |
| --- | --- | --- |
| use of an uninitialized variable | **yes** | `nameuseFlow` for a read and `nameuseFlowBorrowed` for a borrow (`&c`, `&mut c`, a method's receiver, a field's borrow), on the state along the walk in source order, the arms of an `if` joined: "initialized on one branch" reads as initialized after it, but the path walk then refuses a local declared without a value, of any type, where some path reaching a read or a borrow gave it none. A field or an element stored into a variable that holds no value on every path is refused too (`assignlvalrtype`, the path walk's `dropPartUse`): there is no per-field initialization. An assignment's target is read only for the parts of it that are values — its index and its dereference — never for the base of a partial write |
| use after move | **yes** | `nameuseFlow`, a move on any arm of an `if` counting after it; a use some path reaching it moved out — a loop's earlier pass — by the path walk (`dropRefuse`). A field or an element stored into a variable whose whole value was moved out is refused the same way (`assignlvalrtype`, the path walk's `dropPartUse`): the new part would be one nothing releases, so the whole variable is given a value first |
| move out of a global | **yes** | `flowHandleMove`, and `flowResultMove` for a returned value |
| move out through a borrowed reference, any permission | **yes** | `flowHandleMove`, and `flowResultMove` for a returned value |
| move out of a field, leaving a struct with a hole in it | **yes** | `flowRefuseMoveField`, from `flowHandleMove` and `flowResultMove` |
| write through a read-only reference | **yes** | `assignlvalrtype`, `swapFlow` — `MayWrite` only |
| write through a `let` *field* | **yes** | `iexpGetLvalInfo`, taking the minimum of the field's permission and its container's |
| read through a reference lacking `MayRead` | **yes** | `flowLoadThroughRef`, from `derefFlow`, `fnCallArrIndexFlow` and `fnCallFldAccessFlow` — a pointer carries no permission and is not asked |
| a borrow stored into a longer-lived place | **yes** | into a global or through a reference: `assignlvalrtype`, through `assignBorrowLifetimeCheck` (a borrowed parameter's borrow is the caller's, shorter-lived than a global), and the loan walk, for a place it reaches (what a parameter, or a copy of one, points at, stored there directly or by a call, which may store through every writable borrow it reaches, a struct's `&mut` field and one a struct handed by value holds included; an `Rc`'s referent), never a local a reference points at, whatever that local holds, and for a global given the caller's borrow some other way than as a borrowed parameter's own (read through a `&mut &T` parameter, held by a by-value one). Into a variable's own storage, a shorter borrow is legal: a variable's lifetime follows what it holds, and the laundering row below is how it is held to that |
| a borrow swapped into a longer-lived place | **yes** | `swapFlow`, the same check once in each direction: a swap stores both ways, so neither side may outlive a borrow it receives from the other |
| a borrow returned from a function | **yes** | `returnFlowEscape`, one site, looking into a returned `if`, `match` or block arm by arm. The lifetimes it reads: a borrow of a local, of a by-value parameter, of `self` by value or through an owner passed by value is the function's, and an owner handed back as a borrow is a borrow through it; a borrow through a borrowed reference is that reference's, the caller's for a borrowed parameter even through an immutable local copy of it (through a mutable one, that local's block); an `if`, `match` or block used as a value has its shortest-lived arm's. A borrow carried out in a variable assigned after its initialization, or inside another value, is the loan walk's: the laundering and field rows below; so is a borrow of a temporary, an owner made by a call and handed back as a borrow at once among them (the temporary row) |
| a borrow returned through a call, singly or as one of several values | **yes** | `fnCallFinalizeArgs` types the call with the narrowest argument borrow's scope, on a reference node or on a tuple's borrowed elements, which the two rows above then read |
| a borrow passed beside a `&mut` or `&uni` argument the callee could store it through | **yes** | the loan walk (`pwCallStores`): any writable borrow, a method's receiver included, of a place that can hold a borrow (`&T` itself, a struct with a borrow field, an `Option` or `List` of borrows, a slice of them) takes what the other arguments carry for a parameter whose lifetime may be held where it points. Into a place of the function's own that follows flow, as a store written out does: the call is legal, and the place used after a borrow it may hold has ended is refused there (`ErrorFrozen`); into one that may outlive the function, a borrow of the function's own storage, or of a lifetime the caller did not lend there, is refused at the call (`ErrorCallEscape`). A writable borrow whose type can hold a borrow of itself is also taken by what it borrows, one argument being enough (`link(&mut c)`, `pwSelfStored`), where the signature's lifetimes let the callee store it there; a borrow held one level further (`&mut w`, `w` holding a `&mut`) is not asked |
| borrows made one value (a struct, tuple or array literal, a closure's captures, a field assigned or swapped on a local aggregate) that a later store through it, or its `final`, could put one in the place another points at | **yes** | the loan walk asks the parts what a call's arguments are asked (`pwJoinStores`, `pwJoinField`): a borrow of the function's own storage beside a way to a place that outlives it is refused where the value is made (`ErrorCallEscape`), as is a caller's borrow where the place holds none of its lifetime; a struct that only reads the younger borrow is refused too, since it could store it. Not caught: a closure whose body gives a captured `var` an arena node and stores another parameter's borrow in it |
| a borrow coerced to another reference type — widened to a base trait's reference, or made a `&<Trait` | **yes** | `iexpCoerce` types the injected cast with a copy of the target reference type carrying the source borrow's scope, which the rows above then read |
| a borrow **laundered through a variable** | **yes** | a variable's lifetime follows what it holds now, on each path (the loan walk): assigned a shorter borrow, it may use it while its source lives; kept past the end of its source's block and used there, it is refused at the source's end (`ErrorFrozen`); returned, or stored where it may outlive the function, while it may hold a borrow of the function's own storage, it is refused there (`ErrorEscape`) |
| a borrow **captured or stored in a field** | **yes** | a struct, `Option`, array, list or `Rc` holding a borrow carries its loans as a bare borrow does (the loan walk): held in a local and kept past the end of the borrow's source and used there, or handed on by a block past the end of its own variable, it is refused (`ErrorFrozen`); returned, or stored through a parameter or into a global, or handed to a call that may store it so, while it holds a borrow of the function's own storage, it is refused (`ErrorEscape`, `ErrorCallEscape`), and stored into a global while it holds a borrow the caller lent, too (`ErrorEscape`). Nothing is captured yet: an anonymous function reads no local of the function enclosing it |
| a borrow of a **temporary** kept past its statement | **yes** | as Rust: what a variable's initializer borrows, through a place, a recast or a tuple, array or variant literal (`let r = &mk();`, `&mk().n`, `&*mkso()`, `(&mk(), 1)`), or the owner it lends as a borrow (`let r &R = mkso();`), or what a block's final expression, an `if`'s arm or a `match`'s arm there borrows (Rust 2024's extension; given its value where the arm runs, drop-flagged), becomes a hidden local of the block (`varDclExtend`) and lasts to its end. Any other temporary, borrowed anywhere (`f(&mk())`, `&(a + 1)`, `mk().get()`), ends with its statement, and the loan walk roots a borrow of it there: held past the statement and used (`let r = id(mkso()); r.n`, `let r = id(&mk()); r.n`, Rust's E0716), it is refused at the temporary (`ErrorFrozen`); returned or stored away (`fn f() &R { mkso() }`), it is refused (`ErrorEscape`). A lock's guard, the temporary a borrow through `Arc[Mutex, T]` reads through, is such a temporary, and holds its lock to the same end |
| two parameter borrows with different lifetimes | **yes** | named on a signature's references (`&'a T`, `&'a mut T`, `&'a Array[T]`; `'static` the global one), on a type's arguments there (`Option[&'a T]`), and on a struct's fields and uses (`struct Cursor['a]`, `Cursor['a]`; one name in a struct's fields may go undeclared), each name its own lifetime, the unnamed one more, none ordered against another but by a `where` clause (`'a >= 'b`, `'a == 'b`, transitive; a struct's own clause holds wherever it is used) or by what a borrow in the signature implies (`&'a Pair['b]` and `&'a &'b T` order `'b >= 'a`, Rust's implied bounds), never instanced. What a caller lends through a parameter is held in parts: what its reference points at, and what that holds, by lifetime for a struct declaring them (caller loans per part; loan-set entries tagged with a struct's lifetime where it is known exactly, `flowloan.h`). In the callee, the loan walk lets a part out only where the result holds a lifetime it flows to (`loanCallerApart`), and into what a parameter points at only where that holds one, field by field for a struct declaring lifetimes (`loanStoredApart`); at a call, the result's scope, its loans and the store check read of each argument only the parts flowing where they go (`lifeCarry`; `fnCallNarrowestBorrowScope`, `pwCall`, `pwCallStores`), so the result of a method of a local returning its struct's lifetime carries what the local holds, not the local; a call that may move a borrow between a struct's lifetimes leaves what the struct holds no longer known by lifetime (`pwCallMoves`); a `'static` parameter takes only a global borrow; a value whose type holds only `'static` borrows, at any depth (`struct Fault { detail: &'static str }`), lends nothing, so a call's result of such a type carries only its arguments' global loans and a `&mut` to one takes no other, named lifetimes or not, the callee held to the same (`itypeCarriesEndingBorrow`; `pwCall`, `pwCallStores`, `loanStoredStatic`), and such a place, a `'static` field among them, given only a global borrow wherever it is built or stored into, in a body as in a signature (`pwStaticOnly`). A trait's implementation must promise at least what the requirement it satisfies promises (`lifeSigMeets`: a result holding no more, a parameter `'static` only where the requirement's is), and a function taken as a reference exactly what the signature it satisfies promises (`lifeSigsAgree`). A lifetime bound says what a type whose insides are unknown holds outlasts: on a generic function's type parameter, `[T + 'a]` or `where T + 'a`, the pair `'+T >= 'a` in its order, its argument's lifetimes all renamed `'+T` in the instance (`lifeRenamed`), never instanced per lifetime, so the body may store or return a `T` as `'a` and a call carries the argument wherever `'a` flows, a `'static` bound's argument checked global (`pwStaticArgs`); on a borrowed virtual reference, `&<Trait + 'a`, the type holding `'a` and a value returned or stored through a parameter as it holding no borrow not known to last `'a` (`pwBoundHolds`); an owning virtual reference, `Uni[Trait]`, bounded by `'static` as Rust's `Box<dyn Trait>` is, a value made one holding only global borrows (`loanNotStaticIn`). An unbounded parameter's argument inferred from a borrow carries no band into the instance, as a written one carries none (`lifeErased`). Not yet: a bound on a generic type's parameter, or another bound on an owning virtual reference |
| a dynamic arena's reference used with another arena, or on its own | **yes** | invariant lifetimes (`'=a`), checked in type check as brands compared by identity (`lifetime.c`, "Invariant lifetimes: brands"): a reference of one is a key, reaching nothing but through the arena of the same brand (`ar[key]`, `ErrorKeyAccess`); each call of a function whose result names one its parameters do not mints a fresh one, so two arenas never share a brand (`ErrorBrand`); a brand minted in a loop's pass is kept for no later pass (`ErrorBrandLoop`); a key's referent holds no borrow (`ErrorKeyBorrow`). The arena's `[]` is the key's pointer: no check at run time |
| aliasing of borrows | **partly** | a `mut` borrow of a source reached as `uni` (a local) is an alias loan, as one through a shared `mut` path is: any number may be held, the source stays usable beside them, and only what needs the source unique is refused (a move, `&uni`, `&imm`, its end; the freezing row below); an `&uni` borrow excludes every other borrow of the source until its last use (`&mut1` is checked as `&mut` for now); through a shared `mut` path aliasing is the design, and what it must not break is a shape: a reference into an enum's variant may be narrowed through any reference, and is refused only if something could change which variant the enum holds while it is still to be used (the collection rule; `castSumInterior`, `pwNarrowShared`; a name tested for a variant, `if s is Circle`, is narrowed by a reference of the same kind where others may share it, `narrowReceiver`, and where it is read from its own storage is followed the same way while a `mut` borrow of it held at the test may store another variant, `pwNarrowName`; a `&mut` borrow of a local made where it is matched is followed the same way, as is a `&` one while a `mut` borrow of the local made earlier is held, which may still store another variant; otherwise the `&` freezes the local, and `uni` and `imm` have no other name). A borrow a call returns excludes as a borrow of each argument would (a receiver's mutable borrow two-phase), and a call's arguments exclude each other. A borrow held inside a value in a local excludes as the bare borrow would. A copy of a `&mut` borrow of a `uni` source, in a local, a value, a callee or a closure, is another name for what it borrows, and so are a borrow of the variable holding it and a writing reborrow that another variable keeps (`loanCopied`). An element of a resizable collection may be borrowed through a shared path: the borrow is an alias loan of the path it was taken through, which stays readable, lendable and writable (a read-only borrow of a local freezes it against changes), and a change of its shape through another name for the collection, or by a call that might make one, is refused while the borrow is still to be used (the collections declare `ShapeChanging`, and the compiler finds a struct wrapping one so from its methods and the free functions of its module that take it, and a borrow a free function hands out is followed as a method's is; a call or a store is judged from the types it is handed and the bodies it runs, and code the compiler cannot read is assumed to reshape what it is handed, except a call through a virtual reference marked `+ ShapeKeeping`, whose closure, struct or function was checked to reshape nothing it reaches through a shared mutable path, and to write through or drop no unmarked virtual reference it holds, where it became that reference (`shapeKeepsVia`; a function reference it calls is judged by its arguments alone, as is a `self: &` method of a virtual reference it holds); a global changed by code the compiler cannot read is not followed) |
| freezing a borrow's source | **partly** | the loan walk (`flowpath.c`, `flowloan.c`, `ErrorFrozen`): a borrow held in a local, bare or inside a struct, `Option`, array or list the local holds (put there by building the value, by a store into it or through a reference to it, or by a call handed a `&mut` of it), freezes its source until the borrow's last use, on each path — for a source reached as `uni`, against a change, a move, a borrow that would conflict, the source's end, and, for an `&uni` borrow, a read (a `mut` borrow of it is an alias loan: against a move, an `&uni`/`&imm` borrow, the source's end and a change of shape); for one reached through a shared path (a `&mut`/`&ro` reference, a `Rc[mut, T]` owner), only against what would end it and an `&uni`/`&imm` borrow. A borrow a call returns freezes every argument as that argument's borrow would (`list[0usize]` keeps `list` loaned read-only), except that a container declaring `NoLoanMut` or `NoLoanRead` (the arena) keeps only its life (`a.alloc(v)`); an owning reference coerced to a borrow freezes its owner (to a `&uni`, as the borrow `&uni *o` built by type check, not a move), and a `&uni` variable passed where a `&`, `&mut` or `&uni` is wanted is borrowed from (`&mut *r`, built by type check), a fresh and shorter loan, and so frozen, not moved; a call's arguments are checked against each other, a method receiver's mutable borrow two-phase; a holder whose `final` may read its borrow uses it as it dies (Rust's drop check; a collection's elements, behind a raw pointer, are taken as finalized only). Not yet: an element borrow through a shared path |
| array and slice bounds | **yes** | `genlBoundsCheck`, per dimension, and a range's start, end and count (`genlSubslice`): a failed check panics, naming the values it compared (`genlPanic`) |
| **raw pointer** bounds | **no** | unchecked by construction |
| raw pointer deref / arithmetic gated by `trust` | **partly** | `trust` is a keyword whose cover is recorded and reported (`--report-trust`), not yet refused |
| allocation failure | **yes** | null test then a panic naming the size asked for, unless `?` asked for an `Option` |
| what may cross threads | **partly** | the built-in marker `Sendable`, which `thread.start` and sync's channel types ask of what they carry (`ErrorNotSendable`): refused are a borrow of any permission (but an `imm`, `opaq` or `uni` borrow that lasts the whole program crosses, where a generic bounds its parameter `+ 'static` or an actor's parameter is written `'static`, if what it reaches does), an owner that may be aliased without a `RaceSafe` permission or in a region not declaring `ThreadSafe` (`Rc[imm, T]`, `Arc[mut, T]`), a traced reference, and a raw pointer, anywhere a value holds them, through owning references too (`refThreadBinds`, `itypeThreadBound`). A type declaring `Sendable` is taken on trust. Not checked: a `var` global reached from several threads, what a started thread makes for itself (`Gc` on a thread), and anything crossing by a route that does not ask (a raw pointer cast, an `extern` call) |
| a value shared between threads reached only under its lock | **yes**, through a lock permission | `Arc[Mutex, T]`, `Arc[Rwlock, T]` (and `Rc[Rwcell, T]` on one thread): the reference reads, writes, lends and calls nothing on its value (`ErrorLockAccess`); a borrow through it takes the lock and holds it to the end of its statement, or, where a local's initializer made it, to its last use on each path (`borrowLockPlace`, `pwLockPoint`), the guard it reads through dying at the end of its statement or block; the borrow is refused returned, stored outward or used after its guard (`ErrorEscape`, `ErrorFrozen`). A plain `Mutex` held as a value guards nothing the compiler sees. Not prevented: deadlock |
| release of an owning reference at scope exit | **partly** | once, on the paths that still hold it: a variable moved, hollowed or given a value on only some paths carries a drop flag the release tests, as does one stored over. A temporary is released at the end of the statement that made it (of an `if` or `while` condition, or of the right operand of `&&` or `||`), newest first. A temporary a variable's initializer extends is released at the end of its block, as a local is. Leaks for the rest of an array one element was moved out of. One a struct, an enum, a tuple or an array holds, however deep, is released with it. One a module's global holds is released only when the global is assigned over, never at the program's end: an actor, a paused behaviour or a detached thread may reach a global until the process ends ([module](../../compiler/c/doc/nodes/module.md), "Init and final") |

## The four shapes the gaps take

Grouping them is more useful than the list, because each shape fails the same
way wherever it appears.

**1. A rule with a representation but no consumer.** The data is computed and
nothing reads it. `MayAliasWrite`, `MayIntRefSum` and `IsLockless` are set on
every permission and consulted nowhere (`RaceSafe` and a region's `ThreadSafe`
are the thread check's since it was built). These look like working machinery
in a grep and are inert.

**2. A rule enforced at some sites and not others.** Borrow lifetime was the
worst case: the scope is recorded on every bare borrow and checked at three
sites, a return, a store and a call, and a borrow carried through a variable
or inside a value escaped them. The loan walk now reads what a value holds at
the same sites, and the gate walks every function that has one.

**3. A rule enforced on one walk rather than every path.** Initialization and
move state live on the declaration and follow the walk in source order, the
arms of an `if` joined after it (an arm ending in `return`, `break` or
`continue` takes no part: a jump's state goes to its loop's end), and a loop
walked once. So a move in one arm counts as a move after the `if`,
conservatively, and what a loop's later pass
sees is not there. Where a variable's state may differ by path, the path walk
follows every path — for its drops (a drop flag where the paths disagree) and
for the uses a loop's earlier pass leaves without a value — as it does for
freezing; a function without such a variable is not walked twice.

**4. A guard that marks but does not yet refuse.** `trust` is a keyword and
the compiler records what it covers, but nothing is refused for being outside
one: the operations it gates, raw pointer access, calls to unvouched `extern`
functions and the intrinsics the registry marks "needs trust" (`finalize`, the
slice constructors, `readRaw`, `writeRaw`, `moveRaw`, `moveRawInto`, the atomic
operations, `safe-intrinsics.html`), compile with or without it.
`@needstrust` (a function marked so is a site at each call or taking as a value
outside `trust`; its own body is not trusted) and `is trust` (it vouches for the
whole `is` list of a struct) are built, and only reported, not refused.
`core` and `collections` are swept, with their unchecked spots marked and their functions
that need a promise marked `@needstrust`; the other packages follow in rows 1311 to 1315.

**Spellings.** `trust` before an expression takes one operand with its suffixes
and `as` chain, not binary operators, so `trust *p = v` covers the write and not
`v`; a block is such an operand, and `trust { ... }` as a statement takes no
`;`. After a declaration's header and before its body it covers the body: a
function (`fn f(p: *i32) i32 trust { ... }`, whose callers need nothing) and a
struct (`struct S trust { ... }`, covering the methods written in its body).
On a bodiless `extern` function it vouches that calling it is safe, and
`extern trust { ... }` vouches every item of the block. It is refused (1630)
where it has nothing to cover: a bodiless declaration that is not `extern`, a
trait, enum or variant as a whole. A file takes `trust` on its `mod` line (`mod name trust;`, after the name and its type
parameters), which covers that file's text; a folder module cannot be trusted as a whole
(1630), and each of its files that needs it opens with its own `mod name trust;` as a
one-file submodule.

**It is lexical.** The parser records the range of source text each `trust`
covers and `trustCovers(node)` asks whether a node's text starts inside one
(`ir/trustreport.c`); the report asks it now and a refusal would ask the same.
So a closure written inside `trust` is inside it, a generic's or a macro's
`trust` belongs to its own text, and a macro's never covers the caller's
arguments spliced into it. Vouching an `extern` is the one thing that is not
positional: it is a bit on the declaration, which an include file carries as
the word itself. Only the listed checks are meant to turn off inside `trust`;
borrow rules, permissions and type checks stay.

Text the compiler generates is covered whole, as the compiler's own: an actor's
handle and dispatch, a generator's constructor and the methods supplied to an
enum hold pointer operations no user wrote or could write `trust` over. What a
user wrote that such text repeats is checked where the user wrote it.

What the guard would cover can be listed. `conec --report-trust` type checks the
program, prints one line per site outside every `trust` and generates no code:
`deref` (reading, writing, indexing or reaching a field through a raw pointer,
not through a reference), `ref-from-ptr` (a reference or slice made from a
pointer by `as`, a written `&*p` or `sliceFromParts*`, and the owner
`uniArrayFromParts` makes from one; a borrow the compiler made, as for a
method's receiver, is the `deref`), `intrinsic` (a call of an intrinsic the
registry marks `trust`), `extern` (a call of an unvouched extern function,
taking one's address, or reading or writing an unvouched extern global),
`reinterpret` (a written `as` that keeps the bits and is no coercion) and
`reinterpret-text` (one making a `&str` from another reference), `needstrust`
(a call or a taking as a value of a `@needstrust` function) and `promise` (a
struct's `is Sendable` or `is Shareable` that its own fields would not give it:
a field that binds it to its thread, a raw pointer in a generic template, or a
field that is not Shareable; neither a generic's instance nor a struct under
`trust` or declared `is trust` is listed). A `provable` line (a declaration the
fields do give it) is information, not a site. Making, storing, passing and comparing a pointer, its
arithmetic and casts between pointer types are not sites; the report counts
them by file. A closure's site names the function the closure is written in. A
generic's body is read from its instances and each site is kept once, so a
generic never instantiated has no sites, and a
`generic <file>:<line> <name> [<instances>]` line says how many instances the
run made. A macro's site is listed once for each function using it.
`tools/trustmap.py` runs it through
Congo's build descriptions over every package, and over each package's tests and
examples, so that what real code instantiates is counted
(`compiler/c/ir/trustreport.c` is the walk). With `--report-trust` a library
description still writes its include file, which that tool relies on. The tool exits 1
where anything did not compile for the report, and `tools/congo/test_congo.py`
(`TrustMap`) runs it over one package.

**`trust` is meant to be narrow.** It is framed as a remedy for compiler
over-reach — constraints that are "sometimes overzealous, preventing behavior
that may actually be safe, but which the compiler does not have the insight to
confirm" — not as a general escape. Inside it: pointer arithmetic, calls into
unsafe-language externals, casting references to other types.

## Deliberate non-goals

Two things a reader might expect and should not:

- **Compile-time-proven multi-owner data structures are an explicit non-goal.**
  The idea was worked through and rejected: the value-add is not worth the cost
  to the language, the compiler and compile times, for the sake of a few data
  structures that an isolated unsafe API handles just as well.
- **Refinement types are refused.** Data invariants are carried by privacy
  instead — structural matching deliberately skips private fields, so a type's
  invariants are protected by not being matchable from outside.

## What is guaranteed today, honestly stated

If you want a short answer to "what does a clean compile buy me":

- **Types are sound in the ordinary sense** — a value of a declared type has
  that type's representation, coercions are explicit or checked, and the tag on
  an enum variant is real.
- **Ordinary array and slice indexing is bounds-checked**, and allocation
  failure panics rather than returning null: the program ends, saying what
  failed and where, and nothing runs after it.
- **A variable is not read or borrowed before it holds something**, and not
  read or borrowed after its value moved away — on any path, because the check
  is conservative. A field or an element is stored only into a variable that
  already holds its whole value, so no part is ever left unset.
- **Nothing is freed twice by the ordinary paths.** The release machinery
  errs toward leaking.

And that is close to the whole list. In particular a clean compile does **not**
establish that references do not dangle, that mutation is not aliased, that data
does not cross threads unsafely, or that memory is released.

## Hazards

- **An unenforced rule produces no diagnostic**, so its absence has to be looked
  for rather than noticed. The scorecard above is the current answer; re-measure
  before relying on any row.
- **Adding a check may break scenarios that assert the gap.** The corpus records
  unenforced rules by compiling a violation clean. A scenario that starts
  failing may be one your fix correctly invalidated — read it before "fixing"
  it.
- **`assert` is a no-op in the release build**, so any internal consistency
  check written as one is absent from the shipped compiler. The 22 sites that
  meant *unreachable* now call `errorUnreachable` instead and do fire there; the
  ordinary value asserts still do not.
- **`--verify` is off by default.** No corpus scenario fails it today — the one
  shape that did, an empty phi from a valueless loop-as-expression, is fixed and
  covered — but nothing has run it over a program outside the corpus. Malformed
  IR is not a safety property of the language, but it is a way a "clean compile"
  lies.
- **`--checktree` checks IR well-formedness, not safety.** Passing it says
  nothing about any row above.

## What lives elsewhere

- The three axes and what each permits: [References and Regions](references-and-regions.md)
- What flow actually does and does not analyze: [Flow Analysis](../../compiler/c/doc/phases/flow.md)
- Bounds checks, the panics they end in, and pointer levels: [Generation](../../compiler/c/doc/phases/generation.md)
- Re-measuring any row: [Measuring](../../compiler/c/doc/diagnostics/measuring.md)
