Type check has two halves. [Type Check Phase](type-check.md) covers
*when* a declaration is checked — demand, the two marks, re-entry, size,
circularity. **This note covers what the checks decide**: how an expected type
reaches an expression, how an inferred type comes back, and how coercion,
overload resolution, casts, borrows and tuples each reach a verdict.

Read this when a value is accepted where you expected a rejection, when a
diagnostic names the wrong thing, or before changing anything that decides
whether two types fit.

*Provenance: read from source; which nodes consume `expectType`, and that
overload selection is unranked, were checked against every candidate path. See
[Measuring](../diagnostics/measuring.md).*

## 1. Principles — [derived]

⚠ **Read from source; that overload selection is unranked was checked against
every candidate path.** **Unchecked with the author is the claim that these rule
rather than describe.**

1. **An expected type flows down as an argument; an inferred type flows back as
   `vtype`.** One direction each, no unification variables, no backtracking. ▸
   **Forbids** Hindley-Milner-style inference, and **settles** that a type error
   is always reportable at the node where it was found — there is no constraint
   set to blame later.
2. **Deciding and rewriting are separate.** `iexpMatches` returns a verdict and
   changes nothing; `iexpCoerce` is the only function that turns a verdict into
   an injected node. ▸ **Settles** that a check may be run speculatively — which
   is what makes unranked overload filtering possible at all.
3. **Coercion does not report a type mismatch.** `iexpCoerce` returns 0 and the
   caller writes the diagnostic, which is why the same mismatch reads
   differently at an argument, an assignment and a return. It does report six
   other things itself: an operand that is not an expression node at all,
   whatever `fnCallLowerMethod` reports on the `ConvByMeth` path, a `null`
   wanted as anything but a raw pointer (`litAdoptNullType`), a `bool`
   wanted as a number (`ErrorBoolNotNbr`), a `char` wanted as a number or a
   number as a `char` (`ErrorCharNotNbr`), and a slice, text or `cstr` wanted as
   a raw pointer, or a pointer, text or slice as a `cstr` (`ErrorCPtrConv`,
   `iexpCPtrMismatch`, which names `xs as *u8`, `cstr.fromPtr` or `c.ptr()`).
   For the last four it answers 1, so the caller says nothing more. (A string
   literal holding a NUL byte wanted as a `cstr` is refused too, `ErrorCStrNul`,
   in `slitCoerce`; the coercion still goes ahead.)
4. **Overload selection filters, it does not rank.** Exactly one viable
   candidate is a match; two are an ambiguity. There is no best-match score and
   no preference order to memorize.

## 2. The three sentinels are the levers

Every decision below turns on which sentinel is in play. They are singletons
compared by identity, never by tag — see "The three type sentinels" in
[IR Nodes](../nodes/_index.md) for why they are three objects sharing one tag.

| Sentinel | As an expected type | As a found type |
| --- | --- | --- |
| `unknownType` | infer — tell me what you are | not checked yet |
| `noCareType` | statement position, discard the value | never |
| `errorType` | never | already reported; matches anything, silently |

`iexpCoerce` returns success immediately for `unknownType` and `noCareType`, so
"no expectation" costs nothing and injects nothing. `itypeMatches` returns
`EqMatch` when either side is `errorType`, and `iexpMultiInfer` drops a branch
carrying it out of the type-in-common entirely. That is the whole cascade
suppression mechanism.

## 3. How an expected type reaches an expression

`inodeTypeCheck` takes `expectType`, but **few node kinds consume it**:
`blockTypeCheck` and `ifTypeCheck`, the two nodes that unify several branches
into one value, an array literal's elements, an untyped integer literal (below),
and a type literal's named value, which hands it to its value. Everything else
ignores the parameter and is coerced *after* it has been checked.

**Where the expectation comes from** is the receiver: a variable's declared
type, the function's return type, and a call's parameter or a struct literal's
field when the callee is already known (section 7, stage 1). An `if` or block
given one coerces each branch to it, so `"orbit"` and `"flight"`, arrays of two
lengths, join as the `&Array[u8]` wanted; given none, they must join on their own
(section 6), and do not.

So the normal path is `iexpTypeCheckCoerce`:

1. `inodeTypeCheck(pstate, from, totype)` — check the expression, passing the
   expectation down in case it is a block or an `if`.
2. Return success at once if the expectation is `noCareType`.
3. Report `ErrorNotTyped` and **return success anyway** if what came back is not
   an expression node — a deliberate lie, so one untyped subexpression does not
   provoke a second complaint from every enclosing node.
4. `iexpCoerceIn(pstate, from, totype)`: `iexpCoerce`, except that a string
   literal wanted as a read-only `&T`, `T` declaring `fromLiteral`, inside a function's
   body, becomes the borrow of a temporary `&T.fromLiteral(lit)`, which needs the
   state (the temporary's scope, a local initializer's extension) that `iexpCoerce`
   does not carry ([literals](../nodes/literals.md), "A literal and its neighbours").
   `fnCallFinalizeArgs` coerces each argument the same way.

`litTypeCheck` uses `expectType` for one case: an untyped number literal takes
a number expected type and keeps it — an integer literal an integer type by retyping,
or a float type by becoming a float literal, and a float literal a float type — so its
constant is built at that width, and one
whose value an integer type cannot hold is refused there (`ErrorLitRange`), as
a suffixed literal is against its own type, and a float literal an `f32` cannot hold
is `ErrorFloatRange`. `iexpCoerce` does the same for a literal that reaches it still untyped, because
an overload set's, a generic's or an operator's argument is checked before its
callee is chosen. Neither reaches the branches of an `if` or a block passed as
an overload set's argument, whose literals keep the `i32` default; generation refuses one
whose value does not fit it ([literals](../nodes/literals.md)). **`bool` is the one
number type excluded** — `litAdoptNumberType` refuses it, so a literal meets
`bool` through section 5's `bool` branch as any other number does (through
`isTrue` in a condition, refused elsewhere), rather than being built at `bool`'s
one bit and masked to it. Every other literal is typed by
the coercion in section 5.

## 4. The verdict vocabulary

`TypeCompare` (in `itype.h`) is what every matcher returns, ordered from free to
expensive:

| Verdict | Means | What `iexpCoerce` injects |
| --- | --- | --- |
| `NoMatch` | incompatible | nothing; returns 0 |
| `EqMatch` | same type | nothing, except for a `&uni` lent as a shareable borrow (section 5) |
| `CastSubtype` | compile-time upcast | `newRecastNode` |
| `ConvSubtype` | runtime upcast | `newConvCastNode`, except that a float literal, or a named constant's use whose value is a number literal, is folded into a literal of the wider type (`litWidenFloat`, `litWidenConst`, [literals](../nodes/literals.md)) |
| `ConvByMeth` | convertible by calling a method | an `isTrue()` call |
| `ConvBorrow` | convertible by auto-borrowing | a borrow node |

`SubtypeConstraint` is the second half of the question — *how much conversion
machinery is available at this site*:

| Constraint | Site | Severity |
| --- | --- | --- |
| `Monomorph` | generic monomorphization | no constraints |
| `Virtref` | virtual reference | relaxed |
| `Regref` | regular reference | ordered prefix required |
| `Coercion` | ordinary value coercion | most restrictive |

`iexpCoerce` always asks with `Coercion`; `iexpMatches` otherwise forwards
whatever constraint its caller passed. The looser constraints exist for
reference and generic matching, which ask the same matchers a weaker question —
`structMatches`, for one, re-enters `iexpMatches` with `Monomorph` on its
monomorphization branch.

## 5. Coercion

`iexpMatches` layers expression-level fallbacks on top of pure type subtyping,
**in this order**, stopping at the first that answers. Ahead of them all, a
`null` not yet typed answers alone: `EqMatch` for any raw pointer type, `NoMatch`
for anything else.

1. `itypeMatches(totype, fromtype, Coercion)` — the type-only question,
   dispatched by the *target* type's tag to `nbrMatches`, `structMatches`,
   `refMatches`, `arrayMatches`, `fnSigMatches` and the rest. `nbrMatches`
   widens within one kind of number, and leaves `bool` out on both sides: a
   1-bit unsigned to the compiler, it is no number to the language, so it
   neither widens to an unsigned type nor joins one in a branch
   (`nbrFindSuper`). `iexpCoerce` reports a `bool` wanted as a number itself,
   `ErrorBoolNotNbr` naming `T.from(b)`, and injects the conversion so nothing
   that uses the value reports again; an operator or an index that selected no
   method, given a `bool` where a candidate declares a number, says the same in
   place of its no-candidate message (`fnCallBoolOperandWantsNumber`, asking
   `iNsTypeNumberParm`).
   `char` is the same kind of number type: a 32-bit unsigned by tag that
   `nbrMatches` leaves out on both sides (`nbrFindSuper` too), so it widens to
   no number and no number narrows or widens to it, and `iexpCoerce` reports
   either direction itself (`iexpCharNumberMismatch`, `ErrorCharNotNbr` naming
   `T.from(c)` or `char.from(n)`), as an operator's no-candidate message does.
   Its one implicit crossing is a literal's. A character literal as written
   (a `ULitNode` marked `FlagCharLit`, which `litTypeCheck` and `iexpCoerce`
   look for, and `iexpMatches` answers `ConvSubtype` for) takes the type `u8`
   where a `u8` is wanted, if its value is below 128 (`litAdoptCharAsByte`); as
   a binary operator's receiver beside a `u8` argument it takes it too
   (`litAdoptCharBesideByte`, in `fnCallLowerMethod`, since an operator's
   receiver is never wanted as anything). A literal of 128 or more wanted as a
   `u8` is `ErrorCharNotNbr` in its own words. The mark is the literal's alone:
   a named constant holding one, or a char any other way made, is a `char`. An
   unsuffixed integer literal is no `char` either (`litAdoptNumberType` leaves
   it, as it leaves `bool`).
2. **Target is `bool`**: inside a condition only (`iexpInCondition`: the value of an `if` or
   `while` condition, the operand of `!`), look for an `isTrue` method on the source type, or,
   for a variant's value, its enum's (Option's and Result's take the whole enum). Outside a
   condition the answer is `NoMatch` for every type, so a `bool` parameter no longer matches a
   number or a user type in overload choice, and `iexpCoerce` reports a value whose type has an
   `isTrue` as `ErrorTruthOutsideCondition` (1629) and builds the conversion anyway.
   This branch returns in both arms, so a `bool` target never reaches the two
   fallbacks below.
3. **Source is an untyped integer literal** (`ULitTag` with `FlagUnkType`) and
   the target is any number type, or **an untyped float literal** (`FLitTag` with
   `FlagUnkType`) and the target is a float type: `ConvSubtype`. Deliberately not a subtype
   check — a literal goes wherever the author wrote it. `iexpCoerce` retypes
   such a literal before it asks, so this answers only the callers that ask
   without coercing: overload resolution, struct field matching and the branch
   join.
4. **Auto-borrow** (`borrowAutoMatches`): can a borrow of the source produce the
   target reference? The borrow `borrowAuto` then injects carries the source
   lval's scope, as `&[]arr` written out would.
5. **A plain value into an `Option`** (`iexpOptWrapApplies`; Jon, Question 20, 23 Nov
   2026): where the target is core's `Option[T]` and the source does not satisfy it as it
   is but satisfies `T`, the verdict is `ConvSubtype` and `iexpCoerceShape` builds
   `Some(value)` (`propagateWrap`) and type checks it, so a return, a tail, an
   initializer, a store and an argument all take it. One level: `??i32` takes
   `Some(5)` and refuses `5`, and `None` is the outer `None`. Never a `Result`:
   its success stays `Ok(v)`. The value is already checked, so the construction's
   check leaves it alone (`inodeCheckedOnce`): checking an operator's call twice
   corrupts it. A macro's `lazy` parameter never takes the wrap (that argument is
   substituted as written, so the wrap would fail inside the macro's body, and
   `opt && 5` keeps its refusal). `iexpOptWrapOff` switches it off for a trial; a
   selection's first look is made with it off ("Selecting a candidate").

`iexpCoerce` then switches on the verdict and injects, copying source position
onto every node it creates with `inodeLexCopy` so the diagnostic still points at
the author's text. A cast over a borrowed reference is typed with a copy of the
target reference type carrying the source borrow's scope, since the declared
type is interned and shared and cannot hold a lifetime — that is what keeps a
`&<Trait` or a widening to a base trait's reference from reading as global.

A `&uni` reference held in a place (`borrowUniReborrows`: a single borrowed
reference, a borrowed slice or a borrowed virtual reference `&<uni`), wanted as a borrowed
reference of its kind, whatever the permission (`&`, `&imm`, `&mut`, `&mut1`,
`&opaq`, `&uni`), is an `EqMatch`, and handed over as it is it would be the
reference itself, moved if its permission is `uni`. `iexpCoerce` rewrites it
instead to the borrow `&perm *p` a programmer could write (`borrowUniReborrow`:
the target's permission, and the lifetime of a borrow of `*p` from
`iexpGetLvalInfo`, as `borrowTypeCheck` gives a written one; for a slice an
`ArrayBorrowTag` of the dereference the slice's `ArrayDerefTag` type gives, which
generation hands on as the slice itself), a fresh and shorter loan, recovered
after the borrow's last use (`mem-permissions.html#recovery`, "Getting a permission back").
Every coercion site gets it: an argument and a method's receiver
(`fnCallFinalizeArgs`), a declaration or an assignment, a branch's value, a
return. A local with no declared type, whose initializer is such a reference,
gets it too (`varDclTypeCheck`: there is no coercion to ask, the type being the
initializer's own). So does the receiver of a slice's own method (`len`,
`maxlen`, declared on `arrayRefType`), which `fnCallLowerPtrMethod` selects
without a coercion: it makes the rewrite itself, to the read-only slice the
method's `self` is, so `s.len()` borrows from a `&uni` slice `s` and does not
move it.

The rewrite makes the borrow with no permission check of its own, so
`borrowUniReborrows` also asks how the place is reached. A `&uni` held in a place
reached through a reference that is not `uni` (`iexpPathNonUniLink`: `*r` for an
`r` of `& &uni T`, `&mut &uni T` or `&imm &uni T`, however deep the link) may be
named by others, so it is not borrowed from as `&uni`, nor as `&imm` unless the
link is `&imm` (`borrowUniHeldShared`). The answer is then no, and the `&uni`
goes where it is wanted by value: a move out through a borrow, which flow refuses
(`ErrorMoveOut`; through a `&`, the coercion has already reported
`ErrorBadPerm`). A variable the compiler makes to hold what a `match` or the like
looks at asks for no permission, so it borrows what the path allows instead,
`&mut` where every reference writes and else `&` (`borrowUniHeldLook`). A written
borrow meets the same rule through the place's
permission: `iexpViewpointPerm` reads a `&uni` held behind a writable reference
that is not `uni` as `mut`, so `&uni **r` and `&imm **r` are `ErrorBadPerm`,
while `&mut **r`, `&**r` and a store `**r = v` stay.

A `&uni` held where the path allows is reborrowed also where the conversion
changes its kind or type (`borrowUniReborrowsAcross`, `borrowUniReborrowAcross`:
`borrowUniReborrows` without the same-kind test): a `&uni Thing` made a virtual
reference `&<imm Named`, a `&uni` array made a slice, a `&uni Derived` made an
`&imm Base` (`iexpCoerce`'s `ConvSubtype` and `CastSubtype`, after the shared-path
check below). The reborrow `&perm *p` keeps the type, and the conversion is made on
it, so the converted reference holds the loan; copied as it was, it was a second
path to the referent with no loan, and a write through the `&uni` freed or changed
what it pointed at (`ref_flow_uni_convert_loan`; `ref_uni_convert_success` what
runs). A `&uni Derived` wanted as `&uni Base` stays a move (`CastSubtype`, wanted
permission `uni`), so no second `&uni` is left.

Four uses make no reborrow where the path is shared, so each asks the same (`borrowUniSharedPlace`,
`borrowUniSharedRefused`: `ErrorBadPerm`):

- a coercion that builds a conversion, to a virtual reference, a slice or
  another type of reference (`iexpCoerce`'s `CastSubtype` and `ConvSubtype`),
  wanting `&uni` or `&imm`, from a `&uni` held in a shared place (one held
  uniquely is reborrowed, above);
- a pattern written `&uni` or `&imm`, a variant's (`castIsTypeCheck`) or a
  trait's virtual reference (`castTraitIsCheck`). A pattern that adopts
  the matched reference (`castPatternAdoptRef`) adopts `&mut` or `&`, as the
  path allows, in place of the `&uni`;
- an enum's method dispatched on the variant (`fnCallLowerTraitMethod`), where
  the path writes: refused for a `self` of `&uni` or `&imm`, and otherwise the
  receiver is borrowed `&mut` before the virtual reference is made
  (`borrowUniHeldLook`);
- a value given by a block, an `if` or a `match` arm. What receives it may be
  typed `&imm`, which does not move, so flow asks the arm's value itself
  (`flowHandsMoved`) and refuses the move out (`ErrorMoveOut`).

A `&uni` held in a place reached through a borrow that only reads (`*r` for
`r: & &uni Shape`) lends only `&`, which a pattern written `&mut` or `&<mut` asks
more than (`borrowUniReadPathRefused`, `ErrorBadPerm`, called beside
`borrowUniSharedRefused` in `castIsTypeCheck` and `castTraitIsCheck`). `permMatches`
takes `mut` from `uni` and nothing else applied the viewpoint rule, so the pattern
wrote through a `&` (row 1048; a permission hole, no use after free found). The
check is for a held `&uni` only: a `& &mut` and a `&mut &uni` keep their `&mut`
patterns (`borrowHeldRefLendRefused` is wider, and is not used here for that reason).

An owning reference that is its value's only holder (`borrowOwnerLendsUni`: a
move-typed owner, a `Uni` or a `Rc` still `uni`, held in a place), wanted as a
borrowed reference that may not be shared (`&uni`, `&mut1`), is a
`CastSubtype`, and a recast to a move type would move the owner into a borrow
that ends nothing. `iexpCoerce` rewrites it to the borrow `&uni *o`
(`borrowOwnerLend`, built as `borrowUniReborrow` builds its reborrow, typed as a
borrow of what the owner points at) and coerces that on, which is still a recast
where the wanted type is an enrichment's. An owner wanted as a `&` or `&mut` is
left the recast flow analysis reads as a borrow (`pwOwnedLent`). A temporary
owner is not a place, and is not rewritten.

An owning virtual reference (`Uni[Trait]`) wanted as a borrowed one (`&<mut
Trait`, `&<Trait`) is the same recast, read as the same borrow. A virtual
dispatch's receiver is the one argument no coercion reaches — the selected
method's `self` is a plain reference to the trait, which a virtual reference
does not match — so `fnCallFinalizeArgs` first recasts an owning receiver to
the borrowed virtual reference `&<perm Trait`, `perm` the method's own for
`self` (`fnCallLendVirtOwner`); left alone, the owner was passed as itself and
moved. A virtual reference may not be dereferenced in source, but the compiler
builds the borrow `&perm *v` anyway (`borrowDerefOf`, typed `VirtRefTag`, markers
kept; generation copies the (data, vtable) pair, forming no object place), so flow
sees a borrow of `*v`, as for any reference: an owner wanted as a `&<uni` (a
parameter, a `let`, or a `self: &uni` receiver) is lent by it (`borrowOwnerLendsUni`
accepts a `VirtRefTag` owner), and a `&<uni` held in a place, wanted as a `&<uni` or
dispatched through, is reborrowed (`borrowUniReborrows`, and `fnCallLendVirtOwner`
for the receiver, with the permission `self` declares), so a second call is no use
after a move (Bug 19). The written spelling `&uni *v` is still refused (1031).

**One rule, spelled once, for a callable satisfying a signature** (`fnSigMeetKind`):
a function reference's type (`fnSigMatches`), a callable made of a plain function
(`&<fn`, `refvirtMatchesRef`), an owner `Uni[fn(sig)]` (`typelit.c`), a generic's
`fn(sig)` constraint (`genericSigMeets`), a module satisfying a module trait
(`modtrait.c`) and a method satisfying a trait's (`fnSigVrefMeets`) all ask it, and
the variance is easy to get backwards:
**parameters are contravariant** (`itypeMatches` is asked from the implementation's
to the requirement's), **the return type is covariant**, and the verdict is the
most expensive of all the parts. A part that is a `CastSubtype` must also be one
layout (`fnSigRecastSameLayout`): a call through the requirement passes and reads
the value as the requirement has it, so a reference or an enrichment and its base
recasts, and a variant held by value for its enum (or the reverse), or an array
of them, does not: it would be read as another value, so it does not satisfy, and the
mismatch is `ErrorFnRefByValue` on every route (`fnSigLayoutDiff` finds the
position, `fnSigLayoutSpell` words it; each route puts it in its own message),
naming the position. A conversion (`ConvSubtype`: a wider number, a value made an
`Option`, a reference made a virtual one) never satisfies. The calling convention each
is marked for must be the same (`ccall`), except for a method's. The lifetimes
named on the two signatures satisfy as a method's do (`lifeSigMeets`, below), on
every route: a plain function reference once demanded that they agree
exactly (`lifeSigsAgree`), so a function whose result holds fewer borrows than
the type says was refused where the same function standing as a trait's method
was not. Two signatures that promise differently are still two types
(`fnSigEqual` includes `lifeSigsAgree`, spelled apart by `lifeSigSpell`).
A module's or a struct's method satisfies a
trait's requirement (`fnSigVrefEqual`, or `fnSigVrefMeets` where its types are
a recast's difference from the requirement's: nodes/struct.md, "A method satisfies a
requirement as a subtype"; every other route above asks the same test,
`fnSigMeets`) where it promises at least what the
requirement does (`lifeSigMeets`), digit by digit of the same promises: its
result, and what it may store through a writable parameter, holds no part
the requirement's may not; a parameter is `'static` only where the
requirement's is; a struct's slots are named apart wherever the requirement's
are. A parameter is stored through only where another parameter could lend
something to store, so a lone `self: &mut` is not (`lifeSigPromises`): a
cursor's `next(self: &mut) Option[&'a T]` satisfies `Iterator[&T]`'s `next`, which
names no lifetime and whose `Self` holds no borrow. Where a method has another
parameter, the requirement's receiver stands as the implementor's in deciding
that it is stored through (a trait's `&mut Self` holds no borrow to say so), and
what may flow into it stays what the requirement writes: a lifetime-generic
struct's method with an `i32` parameter satisfies the trait's, and one that stores
its parameter does not meet one that stores nothing. So a method may return `'static`, or a longer lifetime, where the trait's
result may hold its receiver, and take any borrow where the trait asks for a
`'static` one, as Rust's more general impl may. What a signature promises is read part by part of each
parameter -- its own reference's lifetime, and what that holds, by slot for a
struct declaring lifetimes -- with its `where` clause's order and its
structs' (`lifeSigCheck`, run as the signature is type checked, which also
marks a signature naming a lifetime only through a struct's `Self`). Two
signatures whose parameters lend different parts -- a trait's `Self`, and the
`Self` of a struct declaring lifetimes that implements it -- agree where each
parameter's lending flows alike as a whole: a call through the trait carries
the receiver whole wherever the implementation carries any part of it, the
cautious side. A
lifetime is never instanced: a generic is instanced at its type arguments
with every lifetime erased from them (`lifeErased`), a function type's
promises excepted, and every band an argument inferred from a borrow carries
(`RefNode.scope`), and the instance's use keeps the arguments as written for
the lifetimes they name (`NameUseNode.lifeuse`). An invariant lifetime is the
exception, kept and named by its first occurrence ("Invariant lifetimes: brands").

## 6. Unifying branches

`blockTypeCheck` and `ifTypeCheck` fold one branch at a time: coerce the branch
with `iexpTypeCheckCoerce`, then fold its type into the type in common with
`iexpMultiInfer`. `blockTypeCheck` checks its final expression first, and then
reaches both through `iexpMultiCheckedCoerceInfer`, the half of the
`iexpMultiCoerceInfer` wrapper after the check; `ifTypeCheck` calls the two
directly and is otherwise the same fold. A block folds its final expression
*and* every `break` registered against it; an `if` folds one branch per
condition. **A path that jumps away is not folded**: a block's final call
returning `Never` becomes a `return` rather than a value (`fnCallIsNever`), and
an `if` branch ending in a `return`, `break` or `continue` gives the `if` no
value (`ifBlockJumps`), so neither has a say in the type in common.

`ifTypeCheck` carries three obligations a block does not: each condition is
coerced to `bool` (which is where implicit `.isTrue` reaches a conditional), a
closed-variant `is` chain that covers everything is rewritten into the `else`
by `ifExhaustCheck`, and a value-producing `if` with no `else` is `ErrorNoElse`.
A `match`'s `if` is judged instead by `ifMatchCover`, once all its conditions are
checked: its cases must cover the enum's variants, the bool's two values and the
combinations of its columns, or it ends in `else` (`ErrorMatchNotExhaustive`), and a
case or `else` that can never run is `ErrorMatchUnreachable`.

`iexpMultiInfer` does three different things depending on the expectation:

- **`noCareType`**: everything matches, nothing is inferred.
- **`unknownType`**: the first branch sets the type in common; each later branch
  must be the same type or have a supertype in common with it, found by
  `itypeFindSuper`. No common supertype is `ErrorInvType`, reported on the
  branch. **Note what the third branch is compared against**: once two variants
  have widened the type in common to their trait, a third is asked for a
  supertype of *the trait and a variant*, not of two variants. `structFindSuper`
  and `structRefFindSuper` answer both shapes. Answering only the first unifies
  two branches and fails on three. Two references of one permission join only
  through their pointees, and only struct pointees have a supertype: `&i32` and
  `&i64`, or a `&Point` and an `&i64`, have none. `structRefFindSuper` is handed
  any two pointees, so it is the one that checks both are structs. A writing
  reference joins at a base only where each branch coerces to it, so `&mut` stays
  invariant (`refFindSuper`). Two
  references or slices differing only in permission join at the least permission
  both coerce to (`refPermJoin`; [References](../nodes/references.md), "Joining
  two reference types").
- **a real type**: every branch is matched against it directly, and the type in
  common becomes the expected supertype as soon as two branches differ.

**A supertype discovered late forces a second pass.** When the expectation was
`unknownType` and the fold ended at `CastSubtype` or `ConvSubtype`, the branches
checked before the supertype was known were coerced to the wrong target. So
`blockTypeCheck` re-runs `iexpCoerce` over every break and the final expression,
and `ifTypeCheck` re-runs it over **the last statement of each branch block**,
not the block itself — generation requires the branch to stay a block node.
Anything added to a block's or an `if`'s value paths has to be reachable from
that second loop too.

## 7. Calls, methods and overloads

`fnCallTypeCheck` is the largest function in the phase, and serves several
syntaxes that all parse to the same node shape. Read it as three stages.

**Stage 1 — syntax, before the callee is known.** Macro call, `<-` given a
list of entries or a construction's contents, argument type checking, generic
substitution. `methfld` is what
distinguishes a call from an operator or member access: `TWO + 1` is objfn
`TWO`, methfld `+`, one argument.

**An argument is checked against its parameter's type when one declaration is
all the callee can be**: a function named directly that is not generic (its
name checked ahead of the arguments), a method the receiver's type binds to one
`FnDcl` that is not generic (after `self`), and a literal of a struct named
directly that is not generic (each value against the field it will fill,
`fnCallTypeLitField`: a named value by name, a value by position while no named
value precedes it). An argument with branches (an `if`, a `match`, a block) is
also checked against a type when the call is an operator whose receiver's method
takes one type there, or a generic whose other arguments and expected type say its
type parameters (`genericFnArgExpect`). Every other argument is checked with no
expectation: an overload set's, because their types are what selection filters
on, and a generic's, because they are what it infers from. The
coercion in `fnCallFinalizeArgs` still runs on every argument; one checked
against its parameter already matches it.

**Stage 2 — make the callee knowable.** Type check `objfn`, unless it names an
overload set — that one path deliberately skips the name-use check, so the
overload name stays rejected everywhere except here. Then rewrite the shapes
that are not yet calls: a type becomes a constructor (`FlagIndex`) or its `init`
method; a bare method name becomes `self.method`. An overload set's selected
candidate may be a generic bound only by function signatures: it is judged by its
arguments' types (`genericOverloadViable`), and instantiated once chosen, its
instance then the callee the rest of the call is checked against
([fncall](../nodes/fncall.md), "Selecting a candidate").

**Stage 3 — dispatch on the receiver's type tag**, after a tuple element
numbered through a reference or pointer (`fnCallLowerRefIntField`), to `fnCallFnSigTypeCheck`,
`fnCallLowerMethod`, `fnCallLowerPtrMethod`, `fnCallArrIndex` or
`fnCallLowerIntField`.

**A row of a `SoaLayout` type** is lowered before any of that, in `fnCallTypeCheckNode`
(the hooks `fnCallSoaField` and `fnCallSoaRow`), and in `assignTypeCheck`'s dispatch and
`borrowTypeCheck` for the two places a call node is not what holds the row. `SoaLayout` is a
built-in marker trait (`soaLayoutTrait`, as `AtomicValue` is); the collections package's
`SoaList` declares it, and the compiler knows no other type by it. The type is read without
checking the receiver (`fnCallPeekTypeDcl`: a variable's declared or inferred type, or a field
of one, through a reference), because the index would otherwise check it a second time.
- `ps[i].f`, a field read whose receiver is a plain index of such a type, becomes `ps.f[i]`:
  the index node is reused as the new index, with the field read made its receiver
  (`fnCallSoaFieldLower`). **Reusing the index is what keeps the set-place mark** that
  `fnCallSetPlace` laid on it for `=`, `+=`, `++` and `&uni` before this node was checked;
  a new node would be read as `ps.f[i]` in read position and refused as no lvalue. `=` needs
  one more step (`assignTargetsTypeCheck` injects the deref a set index carries, as it does
  for an index written directly). `&uni ps[i].f` is lowered in `borrowTypeCheck` ahead of
  `borrowReassocIndex`, so it is `&uni ps.f[i]`, the column's own borrow, with the loans it has.
  No permission or coercion rule is added: everything after the rewrite is `List`'s.
- A name that is not a field of the instance (a method of the list, a misspelling) is
  `ErrorSoaNoColumn`, naming the row type taken from the instance's first type argument.
- `ps[i]` alone, read, is `ps.rowAt(i)` (`fnCallSoaRow`); `ps[i] = r` is `ps.setRowAt(i, r)`
  (`fnCallSoaRowAssign`, which replaces the assignment node). Both methods are
  `where T is Copy`, so a move type's row is refused by `ErrorWhereAbsent` at the call.
  `ps[i] += r` and `&ps[i]`, `&mut ps[i]`, `&uni ps[i]` are `ErrorSoaRowBorrow`: the row is
  split into columns, so no one value exists to borrow or change in place.
- The type is read for a variable, a field path (`self.ps`), and a call of a non-generic function
  or method by its declared return type. A receiver whose type cannot be read before it is
  checked (a generic call, a closure's result) is not rewritten, and `ps[i]` meets the
  ordinary index and its `[]`.

### Selecting a candidate

`iNsTypeFindMethod` walks every candidate, tests each with `fnSigViableCall`,
and **alters nothing**. Viability is: no more arguments than parameters, the
receiver passable as parameter 0 (a virtual reference, which never coerces to
the `&Trait` parameter 0 declares, where parameter 0 is a reference whose
permission its own grants, as `permMatches` decides for a plain one), every argument `iexpMatches`-compatible with
its parameter, and every unsupplied parameter carrying a default. Two viable
candidates is `OverloadAmbiguous` and an error, not a tie-break, with one ranking
rule, the first (Jon, Question 20, 23 Nov 2026): the call is tried first with the
plain-value wrap into an `Option` switched off (`iexpOptWrapOff`), and the wrap joins only
when no candidate takes the call as written, for functions (`iNsTypeFindMethod`) and
macros (`macroSelect`) alike. So `pick(5)` beside `pick(x: ?i32)`, and `opt || 0`
beside Option's two `||` macros, keep their meaning. One conversion
is not counted at first: a string literal lent as a temporary to a `&T`. A call
no candidate takes, with a string literal among its arguments, is asked again
with it counted (`slitBorrowFallback`), so that conversion never competes with
a candidate that takes the literal as the `&str` it is. Last of all, a call still
taken by no candidate is asked with a plain value lent to a `&T` parameter
(`borrowLendMatches`, [fncall](../nodes/fncall.md), "Lending a value").

**Coercion happens once, after selection**, in `fnCallFinalizeArgs`: coerce each
argument to its parameter, then append defaults for what was not supplied. This
ordering is the reason selection can be a pure filter.

Three adjustments are worth knowing, two because they are asymmetric on purpose:

- **The deref retry.** A receiver held through a reference or pointer still
  satisfies a method declaring `self` by value: `fnCallLowerMethod` calls
  `derefInject` and selects again. It runs *only* when no candidate matched at
  all, so a genuine ambiguity is still reported as one.
- **The borrow retry.** A receiver held as a value — never a pointer — reaches a
  method wanting `self: &` or `self: &mut` by being borrowed, the weakest
  permission a candidate accepts first (`fnCallBorrowReceiver`,
  [fncall](../nodes/fncall.md)). It runs after the deref retry, so a by-value
  candidate is always preferred, and it borrows through `borrowMutRef`, so the
  permission and lifetime rules are a written borrow's.
- **An operator written on a pointer does not reach through.** `p + 2` offsets
  the pointer because `ptrType` declares `+`; `p * 2` is an error rather than
  quietly becoming `(*p) * 2`. `FlagOperator` is what records that the source
  wrote an operator, and the retry is skipped when it is set on a pointer
  receiver.

Visibility is checked on **the binding the caller's name reaches** — a
method's `DclPrivate` bit, or the spelling of a field or an overload name — so
a public overload name may legitimately select a private concrete candidate.

## 8. Casts and `is`

Two syntaxes and a pattern's binding, all `CastNode`:

| Source | Node | Meaning |
| --- | --- | --- |
| `x as T` | `newRecastNode` | reinterpret the bits |
| `x is T` | `newIsNode` | is this the runtime type? |
| `case let &Circle(c)` | `newConvCastNode` (`FlagConvert`, `FlagMatchBind`) | the matched value, narrowed, for the bound variable |

**Reinterpret requires identical bit size** (`castBitsize`), except to a struct,
which is size-checked in generation, and held to a coercion to it (a struct, an
enum or a `char` target is `ErrorAsTarget` otherwise), makes an owner, a writing borrow, or a borrow over types
holding an owner only of what a coercion gives, but for a variant's owner widened where no holder can find another
there (`castRefViewCheck`), and never
joins pointer-sized `usize` or `isize` to a
fixed-width number, whose widths agree on some targets only
(`ErrorPtrSizedAs`, [cast](../nodes/cast.md)). **Convert**, a bound pattern's, permits reference to
reference, virtual reference to reference, `SameSize` struct to struct, and a
borrowed reference to an enum to the virtual reference to a trait that a trait
pattern names (`FlagTraitBind`, [cast](../nodes/cast.md), "Trait patterns"). A
ref-to-ref conversion drops `FlagConvert` on the spot — it is a bitcast after
all. Everything else is `ErrorInvType`, usually after the pattern's `is` test
has refused the narrowing. A number converts with its type's `from`
([literals](../nodes/literals.md)); `into` is retired, refused at parse
(`ErrorInto`).

`castIsTypeCheck` — reached from the `is` keyword, which `parseCmp` handles at
comparison precedence — decides only whether a **downcast specialization** is
possible, and it needs a discriminant to do it: without `HasTagField` on the
source struct, or a virtual reference match, it refuses. Regions must be
identical — two regions are represented differently in memory, so no recast
exists between them, not even into a borrow. Region and permission downcast
covariantly while the structure is contravariant.

**Before any of that, a pattern's bare name is bound against the matched value**
(`castPatternBind`): a variant of the value's enum, reached through a reference,
wins over the name's lexical meaning, and an instance's variant list supplies a
generic variant's type arguments. A name neither answers is `ErrorUnkName`; one
written with type arguments that only the matched enum has is `ErrorPatArgs`; one
that names a value is `ErrorNotType`. Each is reported by the `is` test alone —
the conversion a bound pattern also desugars to binds the same way and stays
quiet — and binds the name to `errorType`, which silences the variable the
pattern declares. The rule is [Names and Namespaces](../../../../doc/design/names-and-namespaces.md),
"A variant bare in a pattern".

## 9. Borrows: where type check stops

`borrowTypeCheck` establishes the reference *type* and nothing about its
lifetime. In order: reassociate an index chain; refuse a temporary with its own
message rather than "must be lval", because every operand a borrow refuses is
refused for that one reason; auto-deref a suffixed borrow through a reference;
extract lval, permission and scope with `iexpGetLvalInfo`; infer the value type
from the lval; check the requested permission with `permMatches`; build the
`RefNode` carrying `borrowRef` as its region and the lval's scope.

**The scope it records is checked by flow analysis, not here — and not at the
borrow site either.** `borrowFlow` checks only that the borrowed place was not
moved out, and no scope. A borrowed reference
can outlive what it points at by being stored, returned, or handed to a call
that stores it through a `&mut` or `&uni` parameter to a place able to hold a
borrow, and those are the places checked,
all during flow. Type check's other contribution is the scope a call's result
carries: `fnCallFinalizeArgs` types a call that returns a borrowed reference
with a reference node of the call's own, whose scope is the narrowest among
the borrowed arguments, because the declared return type is one node every
call site shares. A call returning several values gets a tuple type of its own
for the same reason, its borrowed elements carrying that scope.
[Flow Analysis](flow.md) owns the rule; do not restate it here.

## 10. Tuples and multi-value assignment

`assignTypeCheck` dispatches on whether each side is a `VTupleTag`, which is why
there are exactly four helpers — it is a two-by-two:

| lval | rval | Helper |
| --- | --- | --- |
| single | single | `assignSingleCheck` |
| tuple | tuple | `assignParaCheck` — parallel assignment, element by element; as many values as targets |
| tuple | single | `assignMultRetCheck` — a call returning several values; as many as targets |
| single | tuple | `assignToOneCheck` — refused, `ErrorOneTarget` |

Each target takes exactly one value, and a count that is not the targets' is
`ErrorTargetCount`. The single-by-tuple cell splits once more, on the lval's type
rather than on a tag: an lval whose type resolves to a tuple takes the value tuple
whole (`assignOneTakesTuple`), through `assignSingleCheck`, as a declaration's
initial value is. The parser cannot tell `p = 5, 6` for a tuple-typed `p` from
`x = 7, 8`, which is refused, so flow and generation ask the same function. A `_`
target is checked by nothing: it takes the type of its value (`assignAnonTypes`).
The names of a `let a, b = values;` declared with no type are given their types
first (`assignDestructInfer`), each the type of the value it takes.

A value tuple is typed from its own values (`vtupleTypeCheck` takes no expected
type), so where a tuple type is wanted `iexpCoerce`'s `NoMatch` arm coerces it
element by element (`vtupleCoerce`), as it does an array literal
(`arrayLitCoerce`): an unsuffixed `5` becomes the element's `i64`. The counts
must agree. A return's value tuple was already coerced element by element, by
`returnTypeCheck` itself.

The assignment's own type is the rval's type, so an assignment is usable as an
expression.

A field list, `x.(a, b)`, gives a tuple a value of its own: the named fields of a
struct, or the numbered elements of a tuple, as a value tuple of their types, or the
field itself for one name. `destructTypeCheck` lowers it to field accesses, checked
as `x.a` is, where nothing moves, and keeps it as a `DestructNode` where the value is
consumed (a move type, or a value no place keeps); [destruct](../nodes/destruct.md)
says which and why. The tuple it gives is one an assignment's tuple-by-single cell
takes apart, `let a, b = x.(p, q);`, through `assignMultRetCheck` like a call's.

## 11. Invariant lifetimes: brands

An invariant lifetime, `'=a`, is checked here and nowhere else, as an
identity of names. Inside a function each one is a **brand**: a name the
signature writes (a parameter's, or `Self`'s), a name only the result writes
(which a call of the function mints, so the body binds it once, below), a name
minted at a call site or construction in the body (`lifeBrandMint`, spelled
`'=a#n`, which no source can write), or, in a generic's instance, a name by
place (`'=1`, `'=2`). `lifeBrandsOf` reads a type's brands in a fixed order:
a reference's own, then what it points at; a struct's declared invariant
lifetimes as the use names them (`lifeSlotName`; `Self` names its own, a use
naming none a `NULL` place), then its kept type arguments, or an instance's own.
A raw pointer carries none: it is what a region makes its keys from.

**Comparison.** Every value meeting a type meets its brands:
`iexpCoerce` ends in `lifeBrandsCoerce`, as do `iexpMultiInfer` (branches
joining), `iexpSameType` (a swap), a reinterpret cast neither of whose
sides is a raw pointer, and a pattern's conversion (`case let Some[&'=a T](s)`
names the matched value's brands, no others). Outside a binding, a parameter's name is compared by
identity (or a `where '=a == '=b` pair), and a name only the result writes is
bound to the first brand it meets, for the whole function (`lifeBrandAgree`):
one brand per result name, so a body returning two different mints as one is
refused, even on different paths. A brand lost or gained (the two lists of
different lengths, or a `NULL` place against a brand) is a mismatch. Two
signatures agree on brands where the same places carry one brand, and the
same places one only the result names (`lifeSigBrandsAgree`, part of
`lifeSigsAgree`), so a function is taken as a reference only where the
reference's type promises what it does.

**Binding.** `fnCallFinalizeArgs` begins a binding of the callee's names
(`lifeBindBegin`) while it coerces the arguments: each name is bound at its
first meeting and compared after, so an arena and another arena's key are
refused at the key (`ErrorBrand`). A static function reached through a use
naming brands (`List[&'=a T]()`) is bound to them first
(`fnCallBrandPathAdd`, `lifeBindUse`), and so is a generic function's instance
to the type arguments it was called with (`lifeBindArgs`, from the instance
use's `lifeuse`). The callee's `where '=a == '=b` pairs are then held to one
brand (`lifeBindClose`), and the result type is the declared one with each
name replaced by its brand (`lifeBrandSubst`): a name no argument bound is
minted there, fresh for the call site. `typeLitStructCheck` binds a struct's
own names the same way from its fields' values, and from the use where it
names them (`None[&'=a T]`), minting a name no field gives (`DynArena`'s
phantom `'=a`). A field read substitutes the struct's names by the brands its
receiver's type gives (`lifeBrandField`). The injected borrows of a receiver
keep the value's type use, not its declaration, so they keep its brands
(`borrowPointee`).

**Loops.** A loop block's check opens a frame (`lifeBrandLoopEnter`), and a
mint remembers the innermost one open. A brand minted in a pass meeting a
brand from outside it, in a store or a binding outside a call, is
`ErrorBrandLoop`, and so is a `break` carrying one out of its loop
(`lifeBrandBreaks`, once the loop's frame is closed). A variable declared
outside the loop has a type that cannot name the pass's brand, so this is the
identity check telling the author why.

**Keys.** A reference of an invariant lifetime is a **key** (`lifeIsKey`). It
reaches nothing: `derefInject` and `derefTypeCheck` refuse it, and so does a
method, field or index on it in `fnCallTypeCheck` (`ErrorKeyAccess`); `===`
asks which place it names. A key and a borrow are never one type (`refIsSame`,
`refMatches`), and a key is never dispatched through. A key is no borrow: it
has no scope (`iexpIsBorrowType`), holds no loan (`itypeCarriesBorrow`,
`lifeSetAdd` and `lifeGather` skip it), so the loan walk never sees it. What it
names lives in its arena past every scope, so it holds no borrow
(`ErrorKeyBorrow`, at a written type in `refTypeCheck` — once what it names is
laid out, `refKeyBorrowCheck`, since a reference does not lay out its target
while a layout is in flight ([Type Check](type-check.md), "A reference does not
demand its target") — and at a call's result in `lifeKeyBorrow`).

**Generics.** An instance is made with ordinary lifetimes erased, but an
invariant one kept (`lifeErased`), then every brand its arguments carry
renamed by its first occurrence (`lifeCanonBrands`): `List[&'=a Node['=a]]` is
`List[&'=1 Node['=1]]` and `List[&'=a Node['=b]]` is `List[&'=1 Node['=2]]`,
one instance per pattern of equal brands (not per brand), and the memo
compares those names too (`lifeBrandsEqual`). A call through it binds each
place afresh. A trait method's requirement is satisfied by an instance at that
pattern: its receiver is the implementor, whatever the trait spells it as,
so `lifeSigBrandsAgree` reads the requirement's first parameter as the
implementation's when the two are a method and its requirement
(`lifeSigMeets`, `lifeSigsAgree` given `recv`); a struct declaring a brand, or
holding brand-carrying arguments, can then declare `is Trait`. A generic's type arguments carrying brands are kept
on the instance's use (`lifeUseInstance`), a function's as well as a type's.

**Set position.** `x[i] = v`, `x[i].f = v`, an operator changing it in place,
a `&mut` borrow of a place through an index, either side of a swap, and a
`self: &mut` method whose receiver is `x[i]` or a field of it ask the type's `&[]` for the element's
mutable borrow, as Rust's `IndexMut` is chosen for a place written to, for
every index in the chain of field and index steps the place is, whatever its
depth: `assignTypeCheck`, `swapTypeCheck` (each side), an `FlagLvalOp` call and `borrowTypeCheck` mark the
indexes of the place (`fnCallSetPlace`), which `fnCallTypeCheck` lowers with
`FlagBorrow`; a method that writes its receiver is known to only once it is
selected, so `fnCallBorrowReceiver` and `fnCallIndexAsMut` lower the receiver's
indexes again where no method takes the read-only element (`fnCallPlaceAsMut`).
This is what makes `arena[key] = v` a write through the arena.

Nothing here is a solver: every check is two names compared, after at most
one binding of each.

## 12. Hazards

- **`iexpCoerce` returns 0 silently on a type mismatch**, but not on its other
  two failures. A caller that forgets to report a mismatch gets a wrong program
  with no diagnostic; a caller that reports unconditionally can double up on the
  non-expression case. Grep for callers before changing its contract.
- **`iexpTypeCheckCoerce` returns 1 on an untyped operand.** Success there means
  "do not complain again", not "this type checked".
- **The `bool` branch of `iexpMatches` short-circuits** the untyped-literal and
  auto-borrow fallbacks. Adding a fallback below it will not apply to `bool`.
- **Adding a value path to a block means adding it to two loops** — the fold and
  the re-coercion pass in section 6.
- **A node injected during type check takes the lexer's position**, which is end
  of file by then. Call `inodeLexCopy` or the diagnostic points at nothing.
- **A type taken through `itypeGetTypeDcl` has lost its brands.** The
  declaration names the struct's own invariant lifetimes, not the brands a
  use gives them, so a type built from it for a value (an injected borrow, a
  branch's type in common) must be built from the value's `vtype` instead,
  or the value's brands silently become the struct's names.
- **A value reaching a type other than through `iexpCoerce`** meets no brand
  check. Each such path (a swap, a branch, a cast, a pattern) calls
  `lifeBrandsCoerce` itself.

## 13. What lives elsewhere

| Question | Note |
| --- | --- |
| When is a declaration checked, and what may it answer mid-check? | [Type Check Phase](type-check.md) |
| What may type check assume is already bound? | [Name Resolution](name-resolution.md) |
| Ownership, moves, aliasing | [Flow Analysis](flow.md) |
