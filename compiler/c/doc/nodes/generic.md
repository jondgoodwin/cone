Generics and macros have **no node of their own**. A generic is an ordinary
`FnDclNode`, `StructNode` or `ModuleNode` carrying a `GenericInfo` side block;
carrying one is the entire definition. Instantiation is `cloneNode`, and cloning
is what stands in for name resolution on an instance. A generic module is
instantiated by the same memo and the same clone, one declaration at a time
([module](module.md), "Generic modules").

**At a glance.** The parser attaches `GenericInfo` after the name. Name
resolution resolves the **template once, in place**, with parameters hooked.
Type check **never checks a template** — only clones. `genericSubstitute` from a
call either memo-hits an existing instance or clones a new one. Flow and
generation see only instances, reachable **only** through `memonodes`. A
generic's **constraints** are evaluated against the type arguments before the
clone ("Constraints").

*Provenance: read from source; the instance symbols were measured from emitted IR.*

## Principles — [derived]

**Genericity is a side block, not a node kind.** A generic is an ordinary
`FnDclNode` or `StructNode` carrying `GenericInfo`; carrying one is the entire
definition. ▸ **Forbids** a parallel generic IR, and **settles** that every
phase's handling of a generic declaration is its handling of the ordinary one.

**Instantiation is cloning, and cloning stands in for name resolution.** ▸
**Forbids** type substitution into a shared template — there is no environment
threaded through later phases, because an instance is an ordinary declaration
with concrete types by the time anything looks at it. **This is what makes
monomorphization cheap for the compiler**, and it is where
[Performance](../../../../doc/design/performance.md)'s "generics are monomorphized" bet is
paid for.

**Instances are type checked, never the template** [differs: the author intends
to check the template as defined; it was deferred as work, not chosen]. A generic
body holding an error valid for no type argument goes undiagnosed until something
instantiates it.

⚠ **This is a current limitation, not a principle, and the rest of this section
is principles.** It was written here as one — *forbidding* C++-concept and
Rust-trait-bound style checking of the template — which is an implementation
state promoted to a rule, the hazard `_index.md` gives as the whole reason
`[derived]` exists. **The author has since said he expects to check templates as
defined and sees advantages in it.** ▸ **For whoever builds it: checking a
template requires knowing what its parameters guarantee, which is what its
constraints say.** Constraints are built, and checked at each instance only;
checking the body against them where it is declared is the part still owed.
**Under a `||`, the plan is Go's rule** [Jon 27 Sep, accepting Penny's
proposal]: a body governed by `T is A || T is B` may rely only on what *every*
alternative supports — what `A` and `B` both give — as Go's union constraints
let a generic body use only the operations every type in the union has. So `||`
does not stand in the way of declaration checking; `!`, which says nothing of
what a type can do, would, and is not built.

**A constraint is checked by evaluating it, once every argument is known**
[Jon 27 Sep]. ▸ **Forbids** solving one, unifying through one, or using one to
infer a type argument the use did not supply: inference runs first, from the
arguments alone, and a clause is only ever asked of the types that came out.

**Instances are reachable only through `memonodes`.** ▸ **Settles** that
deduplication happens in the IR rather than in the linker, which is why
`linkonce_odr` is a cross-package mechanism only: a described build gives it to
every instance, so that a package's and its importers' copies merge
("Generation").

## Shape

**`GenericInfo`** — three fields, hung off a declaration:

| Field | Meaning |
| --- | --- |
| `parms` | the declared type parameters. Every element is a `GenVarDclNode` |
| `memonodes` | the memo table **and the only path to instances** |
| `where` | a generic type's constraints, as conditions (below); NULL for a function, whose are its `FnDcl`'s |

**A `where` list holds conditions, every one of which must hold.** Each element
is one operand of the `&&`s at the top of what was written. A condition is a
**clause**, `T is Name` — an `IsTag` `CastNode`, the node `p is Mobile` makes,
whose `exp` is a use of the type parameter it constrains and whose `typ` is a use
of the trait or type it `is` — or an `OrLogicTag` or `AndLogicTag` `LogicNode`
joining two conditions. `where T is A and T is B` is two elements; `where T is A
or T is B` one, an `or`; `T is A + B` and `[T: A + B]` are two clauses, and inside
a `||` alternative a `&&` of them. A generic type's list is its
`GenericInfo`'s; every function's, generic or a generic type's method, is
`FnDclNode.where`, so a method that is not generic still has one. Being ordinary
nodes over name uses, the conditions are cloned like any other: in an instance's
copy of a method, a clause over the type's parameter comes out naming the
argument, and one over the method's own parameter stays a use of it.

**`memonodes` is a flat list of pairs** — `[call₀, instance₀, call₁, instance₁, …]`.
Every consumer walks it with `for (nodesFor(...)) { ++nodesp; --cnt; ... }`,
where the extra step inside the body is what makes the stride 2. `NULL` means
never instantiated.

**Registration happens before the instance is type checked**, which is what lets
a generic that recurses at the *same* arguments terminate — the inner call
memo-hits the half-built instance.

**A lifetime is never instanced.** A memo hit compares arguments by
`itypeIsSame`, which ignores a reference's lifetime but for whether it is a
key (an invariant one, below), so `Option[&'a R]` and
`Option[&R]` are one instance; and the instance is cloned from its arguments
with every lifetime erased (`lifeErased`, a function type's promises excepted,
being part of that type), so no use's names leak into the instance's own
types. So is every band (`RefNode.scope`): an argument inferred from a borrow
(`viaLocal(&mut d, &r)` making `T` a `&R`) carries the band of that borrow,
and an instance made from it would hold every use to the first one's, while
one written has none. Erased, a `T` is checked in the body by the loan walk,
which holds what a parameter of type `T` lends as the caller's. The use
`genericMemoize` returns keeps the arguments as written, and the lifetimes
the generic's own name was given, for what they name
(`genericInstanceUse`, `NameUseNode.lifeuse`).

**A bounded parameter's argument is renamed, not erased.** A generic
function's type parameter may carry a lifetime bound, `[T + 'a]` or `where
T + 'a`, which the parser puts in its signature's order as the pair `'+T >=
'a` (`'+T`, `lifeBoundName`, a name no source can write). Its argument is made
the instance's with every lifetime it names, and every borrow it holds
unnamed, renamed `'+T` (`genericInstanceArg`, `lifeRenamed`; a struct with no
lifetimes of its own records it as `LifeUse.held`), and its band dropped, as
a written type argument has none, so the instance's body may store or return
a `T` as `'a` and a call carries an argument for `T` wherever `'a` flows
([Flow](../phases/flow.md), "Named lifetimes"). The renaming is the
parameter's, so it multiplies no instance. `lifeBoundsNameRes` refuses a
bound on anything but the function's own type parameter: a generic type's
parameter takes none yet, since its instance's members are made from
arguments erased (`ErrorLifetimeBound`), and the parser refuses one in a
generic type's brackets or `where` clause.

**An invariant lifetime is the exception.** A key stays a key in the
instance: `lifeErased` keeps an invariant name, and `lifeCanonBrands` then
renames every brand the arguments carry by its first occurrence, `'=1`, `'=2`,
a brand met again keeping the name it was given. An instance is made at the
pattern of equal brands its use has, and what it is instanced at is that
pattern as well as the types: `List[&'=a Node['=a]]` and
`List[&'=b Node['=b]]` are one instance, `List[&'=1 Node['=1]]`, while
`List[&'=a Node['=b]]` is another, `List[&'=1 Node['=2]]`. One instance per
pattern of equal brands, not per brand, and where no invariant lifetime appears
nothing changes. Two different brands stay two names: a brand equals only
itself. One name is no brand yet: while a function is checked, a name only its
result writes and nothing has bound (`lifeBrandFnBindable`) is unresolved, so
it claims no number of the brands' (`seq`). Each unresolved name has a count of
its own (`useq`), so the first is `'=1`, the second `'=2`: `Atlas['=t, '=r]`
keeps its two names two, and `List[&'=r mut Road['=t]]` in `empty()` is the
field's instance, `List[&'=1 Road['=2]]` (counting every unresolved name as
`'=1` refused `packages/arena/examples/atlas.cone` with 1588, found by the batch
gate). `Option[&'=m1 Node['=a]]` (inferred from `Some(ar.alloc(..))`, `m1` the
local arena's minted brand) and the declared `Option[&'=a Node['=a]]` are still
one instance, `'=1` for the brand and for the one unresolved name, and brand
agreement binds `a` to `m1`, once; a name already bound to another brand never
matches. A value of one unresolved name does not reach the other's place
(`lifetime_inv_two_result_names_refused`); an unresolved name's number and a
minted brand's may coincide, and only the pattern is named so: agreement, not
the instance, decides whether they are one brand. The memo compares those names (`lifeBrandsEqual`) as well as the
types. **A typed `let` or an assignment's target adopts brands a call minted**
(Bug 50): `let e: Either[&'=a mut Num, &'=a mut Bin] = Either.L(a)` has `A`
from the value, `&'=m1 mut Num`, `m1` minted by `ar.alloc`, and `B` from the
declared type. `iexpTypeCheckCoerceStated` puts the stated type in
`genericStatedType` while the value is checked, `fnCallTypeCheck` sets
`genericExpectStated` for the one call whose `expectType` is that very node,
and only then (`genericAdoptMode`, with `genericExpectMode`) does
`genericCaptureType` let the declared argument stand for the inferred one
where they differ only in minted brands (`lifeBrandsAdopt`: the substitution
binds each from-brand once, a brand not minted by a call never changes, the
substituted type must be the declared one), and `genericInferType` reads the
declared use's written arguments (`lifeuse->typeargs`, the instance holds them
numbered). A callee's parameter type is also an expectation, and its `'=a` is
the callee's to bind, not a brand in scope (`usee(Some(t), t)`): it is never
the stated type, so it adopts nothing. A struct whose arguments are related (`IterIndexed[T, I:
Iterator[T]]`) is therefore checked, and conforms to its trait, at the
relation its use has. A function's
instance use keeps its arguments as written too, where they carry brands,
for a call to bind the places to ([Type Check
Reasoning](../phases/type-check-reasoning.md), "Invariant lifetimes:
brands").

**`GenVarDclNode`** is `{ IExpNodeHdr; Name *namesym; Nodes *annot; INode *valtype; }`. Its
`vtype` is set NULL and never assigned; `gVarDclTypeCheck` is empty. `namesym`
sits at the same offset as `VarDclNode.namesym` and `NameUseNode.namesym`, which
is what makes the casts in the three `*NameRes` functions safe. `annot` is what
was written after the parameter's name, each `+`-joined name, or NULL. `valtype`
is the type of a **value parameter**, NULL for a type parameter: on a generic the
integer type of `[N: usize]` (below), a compile-time number; on a macro the type
written after the `:`, `[a: T]`, a run-time value — one bracket slot, two
meanings, accepted as such [Jon 26 Oct]. A macro's value parameter written
`a: lazy T` carries `FlagLazy`; a macro method's `self` has no `valtype`. A
trait's associated type is a type parameter of the trait marked `FlagAssocType`,
after the written ones (Associated types, below).

**Why the annotation is one slot, of no fixed meaning.** `[T: ___]` is where a
parameter will be annotated with more than a constraint: a type, making a value
parameter, `[N: usize]`, and a kind, `[e: Expr]`, `[b: Block]`, `[M: Module]` — Jon's
direction that generic and macro parameters be typed like any parameter, by
*"the kind of a parameter"* [Jon 26 Sep]. So
the parser reads whatever names are there into `annot` without deciding, and
what each **resolves to** decides what it means: a trait is a constraint; an
integer type makes a value parameter (`valtype`); anything else is a kind
parameter, refused at name resolution as not built (`ErrorGenParmConstr`). A
generic module's parameter is refused in the parser, as before, since that
declaration takes no constraint yet. A macro reads its own brackets
(`parseMacro`, below): a value parameter's annotation is its type.

**`MacroDclNode`** carries `namesym`, `typeparms`, `parms`, `body`, and a
`memonodes` that is **dead** — macros are never memoized; every expansion is a
fresh clone. `typeparms` are the macro's type parameters, `macro m[T][a: T]`,
NULL when only one bracket list is written; `parms` are its value parameters,
each typed (`valtype`, `FlagLazy`) but a method's `self`. Declared
inside a type it is a member of that type, listed in the type's `nodelist` and
bound in its `namespace` beside the methods, and it carries `FlagMethFld` when
its first value parameter is `self` — the same rule that makes a `fn` a method.
`cloneMacroDclNode` copies it along with the instance's methods when a generic
type is instantiated, hooking each parameter to its own copy first so that the
body's uses of them are copied as uses rather than substituted, while the
enclosing type's parameters *are* substituted — in the body and in each value
parameter's type, so `macro put[self, x: T]` in `Cell[T]` takes an `x: i64` in
`Cell[i64]`. The macro's type parameters are hooked first, so a value
parameter's type naming one names the copy's.

**`CloneState`** carries `instnode` (stamped into every cloned node, and what
`errorMsgNode` walks to print the instantiation trace), `selftype`, and `scope`.
**The declaration substitution map is not in it** — that is three file-scope
globals in `clone.c`.

## Parse

`parseGenericParms` is `[ Ident annot? (, Ident annot?)* ]`, where `annot` is a
`:` and a type (`parseType`) and more joined by `+`, beginning with a name; a `+` with
no type after it is `ErrorNoType` (`parseTypeReq`). **No
defaults.** An empty list is `ErrorNoGenParms`. `annotate` says whether the
declaration takes annotations: a generic function or type does, and the name
after the parameter's goes into `annot` (Shape, above); a parameter ends at its
`,` or the `]`, so `[T: A B]` is the unclosed-list `ErrorBadTok` rather than a
second parameter. A lifetime after a `+`, `[T + 'a]` or `[T: A + 'a]`, is a
lifetime bound, not an annotation (`parseBoundAdd`): a function's go to the
`bounds` order `parseFn` adds to its signature's, and a generic type's are
refused, `ErrorLifetimeBound`.

**A function signature is a bound too**, written bare after `fn`: the first
annotation or one after a `+` (`F: fn(a: &T, b: &T) i32`), and the name after
`is` in a `where` clause. `parseFnBound` reads it as the signature after `&fn`
is read (`parseFnSig` with `reftype` set, then `parseFnSigSettle` as a type: a
parameter may be written as its type alone), with `inlist` set so that a comma
after its return type ends it as in a parameter list, and with a `+` after the
parameters ending it with no return type, since a `+` there joins the next
bound and not a (retired) plus-term type. It keeps the text it was written as
(`FnSigNode.spelled`) for messages. The node is a `FnSigNode` in `annot` or as
the `typ` of the clause's `IsNode`, where a trait's name would be.

**A generic module takes none.** There the comma is required, and a second
name straight after the first is refused with `ErrorGenParmConstr`, reported at
that second name. Recovery skips to the next `,` or `]`, stopping at `;`, `{`,
`}` or EOF, so a whole `+`-combined annotation costs one diagnostic and each
parameter carrying one is reported (a signature's own parentheses are skipped
whole). The parameter survives; whatever followed its name is dropped.
Anything else after a parameter name is still the unclosed-list `ErrorBadTok`.

**A macro reads its brackets itself** (`parseMacro`, `parseMacroParmList`): one
list is its value parameters, `macro m[a: i32, b: lazy T]`; two are its type
parameters and then its value parameters, `macro m[T][a: T]`, the second list
possibly empty, `macro three[T][]`. Each entry is a name and, after a `:`, a type
(`parseTypeReq`, with `inlist` set so a comma after a function reference's
return type ends the parameter), `lazy` before the type setting `FlagLazy` —
a contextual word, read only there, so a module or a name called `lazy` stays
legal. What an entry may be is decided once the list it is in is known: a type
parameter is a name alone (a constraint on one is `ErrorGenParmConstr`, not
built); a value parameter is typed (`ErrorMacroParmType`), except `self`
first in a macro declared in a type (`member`), which is the receiver
expression as it is and takes no type and no `lazy` (`ErrorMacroSelfType`).
`[a i32]`, the type without its `:`, is `ErrorBadTok` at the second name, the
parameter taken as typed so that it is not reported again; recovery is the
module list's, except that a list left open at a `{` ends the parameter
silently, the missing `]` reported once. An empty first list is
`ErrorNoGenParms`.

**`parseWhere`** reads the `where` clause, which stands just before the block:
after a function's signature (and `inline`), and after a type's name, type
parameters and `is`/`extends` clauses. It is an expression over clauses, as an
expression is over values: `||` of `&&`s of terms (`parseWhereOr`,
`parseWhereAnd`), so `&&` binds tighter, and a term (`parseWhereTerm`) is `(`
a whole condition `)`, `Ident is Name (+ Name)*`, each name read by
`parseTypeName`, a lifetime comparison, or a lifetime bound, `Ident + 'a`, or a
lifetime after a `+` in an `is` clause, `T is Name + 'a` (`T is 'a` is
`ErrorWhereForm`: `T` is no lifetime). A comparison and a bound go to the
declaration's order and stand in the condition as a marker
(`parseLifeClause`), so a `||` over one is found and refused,
`ErrorLifetimeOr`, as is a `!` before a comparison; a `!` before a bound's
subject is the `!` that is refused everywhere. The condition's top-level `&&`s are split into the list's
elements (`parseWhereAdd`), appended to the function's `where` or the type's
`GenericInfo.where`. Every other shape is `ErrorWhereForm`, the clause adds
nothing, and the rest of it is skipped to the block: a subject that is not a
name followed by `is` (a relation, `T < Y`; a constraint on a type expression,
`Option[T] is Node`), `!` before a clause or after its `is`, `is` with no name
after it, a `&&` or `||` with no clause after it, and a `(` never closed. A type
with no type parameters writing one is `ErrorWhereNoParms` here; a function's is
known only at name resolution.

**A condition may also follow one entry of a type's `is` list**, after `if`:
`struct Fut[T] is Move if T is Move`. `parseIsCondition` reads it with the same
functions, so it takes the same forms and refuses the same ones, and also a
lifetime comparison, which no instance could decide; the refusals name it a
condition on an `is` entry (`parseInIsCond`). It is kept whole, one condition, not
split at its `&&`s, since it decides one entry rather than listing requirements.
`parseStruct` holds the entry apart, in `StructNode.condis`, as a placeholder
field whose `vtype` is the trait and whose `value` is the condition; it is never
the base, wherever it is written. A refused condition drops its entry, and
recovery skips to the next entry, the type's `where` or its block. A `where` after
the list is the type's requirement, as it always was.

**The inline form takes no `||`.** `[T: A + B]` requires every trait it names, and
`parseGenericParms` refuses `||` after them, `ErrorGenParmOr`, dropping that
parameter's annotation and skipping to its `,` or `]`: a choice is written in a
`where` clause [Jon 27 Sep].

Attached by `parseFn` only in the named branch — so an anonymous function can
never be generic (a closure inside a generic function is cloned into each
instance with it, so it names the function's `T` like any local:
`generic_closure_names_param`) — and by `parseStruct` after the type name. Nothing about the
symbol is decided here: it is spelled at generation, and the type arguments in
its path are what tell one instance from another.

The non-obvious case is a **variant of a generic tagged trait**: it may not
write its own parameters, so the parser synthesizes a parallel list reusing the
trait's `Name`s, and rewrites the variant's `basetrait` into `Trait[P1,P2,…]`.
That is why base trait and every variant each carry their own `GenericInfo` and
their own `memonodes`. A generic enum that extends another gets its copies of the
base's variants the same shape at name resolution — its own parameters and a
`basetrait` of `Enum[P1,P2,…]` — so they instantiate with its own variants
([struct](struct.md), "An enum extending an enum").

## Name resolution

**There is no `genericNameRes`**, because there is no generic node. A generic
function is resolved by `fnDclNameRes`, a generic type by `structNameRes` — the
same functions that handle non-generic ones, with a `genericinfo` prologue. That
prologue pushes the hook table *first* and resolves the parameters inside it,
because resolving one hooks it: done beforehand, the parameter would bind in the
enclosing scope and the matching pop would never remove it.

**The constraints are resolved there too, once the parameters are hooked**, by
`genericConstraintsNameRes`, from `structNameRes` for a generic type's and from
`fnDclNameRes` for a function's. It first folds each parameter's annotation into
the list, as clauses of a fresh use of the parameter and the annotation's name
(a signature stands as it is, to be decided by evaluation) —
refusing, `ErrorGenParmConstr`, a name that resolves to no trait; a parameter
whose annotation is an integer type is taken out first as a value parameter
(below) — and then
resolves every clause of every written condition (`genericConditionNameRes`),
keeping a condition whose clauses each have a subject that is a type parameter
(the function's own, or its generic type's) and a name that is a trait that is
not generic, or an instance of a generic trait written with its type arguments,
`Stack[T]` (`genericNamedGenericTrait`: a call whose head names a generic trait,
given as many arguments as the trait has parameters, `ErrorArgCount`; in a condition
on an `is` entry too, `is Reads[Box[T]] if T is Reads[T]`, made at each instance's
arguments as in a `where` clause), or a type that is neither a generic type nor a trait
(`genericNamedType`): `where T is bool` [Jon 27 Sep], or a type written out as an
instance (`genericIsTypeInstance`: a reference type, a call whose head names a
generic type, or a region applied to a type, `Uni[str]`, whose declaration is asked
by what its `is` list wrote, `regionStructWritesRegionRef`, since it need not be
resolved yet), in a `where` clause and not in a condition on an `is` entry. The inline slot takes the
same, `[T, S: Stack[T]]`, and a name or instance that is an actor trait's handle
(`genericNamedActorTrait`), which an actor's handle that conforms satisfies as well as
the handle itself (`actorTraitMeets`, in `genericConditionValue`'s last two cases). The arguments are resolved with every parameter hooked
(`genericParmsNameRes` hooks them all, then resolves what follows each), so a
bound names a parameter written after it as well as before: `[S: Stack[T], T]`. A generic trait named
with no arguments names no trait, `ErrorGenParmConstr` inline and `ErrorWhereTrait`
in a clause, each saying to give the arguments. A subject that is anything
else is `ErrorWhereSubject`, and a name that is neither `ErrorWhereTrait`; a name
that bound nothing was reported as unknown where it was resolved. A condition
with any clause refused is dropped whole, since a `||` missing a side would say
something else. What is left is the list, the annotations' clauses first. Only
the `where` clause may name a type; in the inline slot a type means a value
parameter (Shape, above). A function that is neither generic nor a member of a
generic type (the resolving `typenode`, which for a variant is the variant,
carrying its enum's parameters) has nothing to constrain: `ErrorWhereNoParms`.

**A condition on an `is` entry is vetted where the type's other `is` names are**
(`structCondIsNameRes`, from `structNameRes`, its parameters hooked), and the
entry is kept in `condis` only if every check passes; nothing of it is taken into
the template. Refused at the declaration: an entry of a trait's list or of an
enum's variant, not built (`ErrorUnbuiltIsCond`); a type with no type parameters
(`ErrorIsCondNoParms`); an entry naming `Copy`, which is written on `Move`
instead (`ErrorIsCondCopy`); one naming no trait (`ErrorInvType`) or a closed
type; and a condition whose clauses do not pass `genericConditionNameRes` called
with the type's own parameters (`genericIsConditionNameRes`), which also refuses,
as `ErrorWhereSubject`, a subject that is a type parameter but not one of the
type's own. The trait it names is resolved on demand, as any `is` name is.

Two consequences that define the phase boundary:

- **A template is resolved exactly once, in place, with its parameters hooked.**
- **An instance is never resolved at all.** `genericInstantiate` goes straight
  from `cloneNode` to `inodeTypeCheckAny`. All name binding in an instance is
  done at clone time — **cloning substitutes for name resolution, using a name
  table whose hook stack is long gone.**

That includes the type-or-value votes name resolution takes by asking
`isTypeNode` of an operand. A use of a type parameter is not a type, so in the
template `&T` and `*T` resolve as a borrow and a dereference; `cloneRefNode`
and `cloneStarNode` take the vote again on the substituted operand, as
`cloneTupleNode` and `cloneArrayNode` do for `(T, T)` and `[2; T]`, which the
template holds as a value tuple and an array literal; `[2; T]` with a type
for T is the old spelling of an array type, and with a value the retired fill
literal, which `cloneArrayNode` refuses as name resolution does
(`ErrorArrayTypeOld`, `ErrorFillLiteral`). The array type,
`Array[T, 2]`, takes no vote: name resolution builds it in the template, its
element the parameter's use, and the clone substitutes the element. A vote whose losing side
is an error cannot wait for the clone, so there the operand abstains:
`inodeIsProvisionalType` recognizes a use of a generic parameter, or a form
whose own vote was cast on one, or a managed reference type whose region is a
generic parameter (`R[mut, T]`), and `ttupleNameRes` lets it vote with neither
side (so `(T, i64)` is a type tuple, not a mix) while `allocateQuesNameRes`
leaves `?T` the `Option[T]` type instead of refusing it. A macro's parameter is
the same declaration, so a macro given a value still clones a value: every
re-decision flips only an operand that was not a type and now is. The refusal
`allocateQuesNameRes` deferred is made at the clone's type check: it marks the `?`
node `FlagQuesProvisional`, and `fnCallTypeCheckNode` refuses one whose operand
is still no type once the argument is in (`'?' is not valid here.`), a value
given to a macro's `?a` among them.

### How a cloned name gets re-pointed — two independent mechanisms

**Type parameters, through the global name table.** `clonePushState` hooks each
parameter's `Name` directly to the **argument node**. `cloneNode`, meeting a
use bound to a generic parameter itself, then reads `namesym->node` and clones
it. So substitution is by *name*, through a global, at clone time — and the
argument is **deep-copied at every use site**, but for a number type standing in
it as its declaration, not a name — what a type check builds, such as the
`Array[u8, n]` a string literal taken as bytes holds. A number type is one declaration for the whole
program, and `itypeIsSame` compares it by identity, so a copy would be another
type: the copy of `Option[Array[u8, 5]]` naming its own enum would miss the memo
and instantiate it again, without end. A struct declaration standing there
would be copied whole, so the type check of a string literal names `str` through
a name use (`slitTypeCheck`). The use must be bound to the
parameter, not to a type alias of it: `alias Item = T` in a generic module,
used as `Item`, is a use of the alias, whose own copy substitutes `T`, and
the name `Item` is hooked to nothing.

**Local declarations, through `cloneDclMap`** — a LIFO stack of
`{original, clone}` pairs, searched backwards, **falling back to the original
when not found**. That fallback is load-bearing in both directions: it is what
makes a macro body resolve at its *declaration* site, and what makes a generic
function's self-recursive call re-instantiate rather than point at itself.

**A generic type's members are in the map too, and before any body.** A body
may name one of its type's static functions, statics or overload names bare, or
through `Self`, and name resolution bound the use to the template's member —
which is never generated, so a call left pointing at it is a call to nothing.
`cloneStructNode` therefore copies each function and static in two steps: every
copy is made and bound in the instance's namespace first
(`cloneFnDclShell`, `cloneVarDclShell`), `structCloneMapMembers` maps each
template member and overload set to the instance's of the same name, and only
then are signatures and bodies copied (`cloneFnDclFill`, `cloneVarDclFill`) —
so a body naming a member declared after it is re-pointed too. The map is
popped when the struct's clone ends, so one instance's members never answer for
another's. A method named bare needs none of this, since type check rewrites it
to `self.name` and looks it up in the instance, but it is mapped all the same.
A tagged trait's variants are separate clones, made after the base's instance,
so `genericMemoize` clones them under a map from the base template's members to
that instance's: a variant's body naming an enum's static function bare reaches
the instance's copy. A function cloned on its own is never mapped to its copy,
which is what the self-recursion above relies on. A bare name inside an enum
extension's braces naming a **generic base's** member is in no map: the base's
instance is made only when the extension's instance is type checked, after the
clone, so type check re-points that use instead ([nameuse](nameuse.md), step 0b).

**A generic type's own name is in the map too, to the instance being defined.**
Inside a generic type's braces its bare name means the instance: `Box` inside
`struct Box[T]` is `Box[T]`, and inside `enum Mb[T]` — its own methods and each
variant's body — `Mb` is `Mb[T]` and a variant's bare `No` or `Mb.No` is
`Mb.No[T]`. Name resolution bound each such use to the template; the instance
does not exist yet. So `genericMemoize` **reserves** the instance before cloning
it (`genericReserve`: an unfilled `StructNode`, mapped from the template), and
`cloneStructNode` fills the reserved node (`CloneState.structshell`) rather than
allocating its own — every bare use the clone copies is re-pointed at it by
`cloneDclFix`, as the clone reaches it. A tagged trait reserves the base's
instance and every variant's before cloning any, since a body may name a sibling
declared after it. Nothing is instantiated to name the instance, so a bare name
never misses the memo and never expands again. **A use given type arguments is
the exception**: `Box[i32]` inside `Box[T]` names another instance, and `Box[T]`
names this one through the memo, so `cloneFnCallNode` puts the template back as
the head of any call whose arguments are types (`fnCallHasTypeArgs`). A
construction or a variant's literal — `Box(v)`, `Mb.No` — builds this
instance and stays mapped. Only a generic
*type* is reserved: a generic function named bare in its own body is a call whose
type arguments are inferred, as it is anywhere else. A generic *module* maps its
own name to the instance too (`modInstantiate`), without a reservation — the
instance module exists before its declarations are cloned — and
`cloneFnCallNode` puts the generic back the same way, so `stack[T].count` inside
`stack[T]` reaches this instance through the memo and `stack[f64]` another.
A generic *type* the module declares is the exception to the exception: the
module's instance maps it to the instance's copy, which `cloneStructNode`
keeps generic (`CloneState.modinst`: its own parameters hooked to themselves,
a fresh memo, its `where` and conditional `is` entries copied for its own
instances to decide), so `Pair[i32]` in the module's body stays mapped to that
copy, the generic its instances are made from, rather than put back to the
generic module's original.

Not yet built: a generic enum's variant that an **extension** copies
(`structEnumCopyVariant`). The copy is cloned from the base's variant template
at the extension's name resolution, where the base has no instance to map to, so
its bare `Mb` or `No` still names the base's template, and the extension's
instance refuses it (`ErrorArgCount`, below). By the ruling it should name the
base's instance at the arguments the extension passes, as a non-generic copy's
bare sibling names the base's variant.

## Type check

**Templates return early.** `fnDclTypeCheck` and `structTypeCheck` both begin
`if (genericinfo) return;` — before the signature is checked, before the body,
before flow. `macroTypeCheck` is empty. A template body is written against
uses of generic parameters, which stand for nothing, so every check would be a
false diagnostic. The cost is silent acceptance — see Hazards.

`genericSubstitute`, from `fnCallTypeCheck` **after** the arguments are checked:

1. Bail unless the callee carries `GenericInfo`.
2. If **any** argument is a type node, take the explicit path: `genericMemoize`,
   then check the replacement, return handled. A generic module always takes
   it, since it has no arguments to infer from: what it is given that is not a
   type is `genericMemoize`'s `ErrorNotType`. A miss there asks
   `modInstantiate` for the instance, which clones, registers and checks it.
3. Otherwise **infer**: build a call node of NULL slots, walk the arguments
   against the template's parameter list, and match each parameter's type
   against its argument's type (`genericInferType`), capturing by `Name` the
   argument's type wherever the parameter's names a generic parameter. The match
   descends through a pointer, a reference and an array reference to what each
   points at (`p: *T` given a `*Fin` captures `Fin`), accepting both the type
   tags and the template's dereference, borrow and allocate tags (Clone,
   above). A managed
   reference type, `Rc[mut, T]`, is still the call it was written as, and
   matches a reference of either shape, its last argument against what the
   reference points at; a region that is a type parameter, `R[mut, T]`, also
   captures the reference's region. An array
   slice parameter also descends into the fixed-size array, or reference to one,
   that the call converts to a slice. A generic type's instance, `List[T]`,
   matches an argument that is an instance of the same generic, found in the
   generic's memo, type argument by type argument; a variant passed for its
   enum is matched as its enum's instance. A function signature, reached
   through a function reference parameter (`f &fn(a: A) R`), matches the
   signature of the function the argument references, each parameter type and
   then the return type, provided both have as many parameters. A tuple type,
   `(P, P)`, matches a tuple of as many elements, element by element (a template
   holds a tuple of type parameters as a value tuple, so both tags are
   accepted). An argument
   type naming a generic's own type parameter — the signature of `&half`, a
   generic function not instantiated — captures nothing. Region and permission
   otherwise take no part: the instance's own check of the call judges them. Any other
   shape captures nothing. A slot filled twice must agree by `itypeIsSame`. A
   captured struct is held as a use of its name: an argument whose type is the
   struct's declaration itself (a block's or an `if`'s value types so,
   `iexpMultiInfer`) would be cloned into the instance as a second copy of the
   struct, methods and all.
   Any slot still NULL is "could not infer". A generic method named bare inside its type's braces
   is called on an implicit `self` that is not among the arguments, so they are
   matched against the parameters after it; named through its type,
   `Holder.pick(&h, 6)`, the receiver is the first argument. The instance's name
   use keeps the `FlagQualified` of the name it stands for, so the second is
   never rewritten to `self.pick` (`genericKeepQualified`).

   **A type parameter that only a bound names** — `T` in `[T, S: Stack[T]]` — is
   inferred last, from the bound (`genericInferFromBounds`, for a function, a
   generic method and a generic type's literal), when a slot is still empty after
   the arguments. For each clause of the `where` list whose name is a generic trait
   and whose subject has its argument, each method the trait requires is matched
   with the argument type's method of that name (the one candidate with as many
   parameters, `genericMatchMethod`): every parameter after `self`, then the
   return type, is matched by `genericInferType`, the trait's signature from its
   template against the method's checked one, capturing what the *trait's* own
   parameters are; those are then matched against the clause's arguments, which
   capture the function's. It fills empty slots only and ignores a disagreement, so
   the constraint, decided afterwards as ever, is what refuses a type whose
   methods contradict one another, naming the method. A slot an argument already
   filled stays. A structural trait has no impl
   to look an answer up in, so the methods are the only place it can be read;
   that is also where an associated type is read (Associated types, below), and
   what its bound says of the trait's other parameters is read in turn off the
   associated type's own methods (`genericInferFromBoundsDepth`: `Cursor is
   Iterator[T]` gives T as what the cursor's `next` gives). A method the type
   has only folded in, a list's `split` lent from its body Array, is matched
   through its alias (`genericMatchMethodArity`). A signature bound, `F: fn() T`, is
   read the same way off the argument: a function type's signature is matched
   with the bound's whole (`genericInferType`'s signature case), a struct's
   `()` method (the one candidate with the bound's parameters and a receiver)
   after its receiver.

   **An array or a slice given for a parameter bounded by a generic trait** —
   `xs: &C` with `C: Iterable[A]`, given `&arr` or a `&Array[T]` slice — has no
   struct for `C` to be: a slice names no type there, and an array has no methods
   of its own to read the bound off. `genericInferArrayBound` captures `C` as the
   body `Array[T]` of the element (`fnCallArrayBody`, the instance core declares,
   whose `iter` an array and a slice call), a struct like any other, so the bound
   is read and decided as for a list; the argument is then converted to the slice
   the instance's parameter is. It applies only where `C` is the subject of a
   clause naming a generic trait; any other parameter of the shape `&T`, given a
   slice, is matched as ever.

   **An unsuffixed number literal passed for a bare type parameter** (`v: T`;
   a `ULitTag` or `FLitTag` with `FlagUnkType`, `genericArgIsAdaptable`) does not capture in the
   first pass, as an untyped `null` does not: it is whichever number type is
   wanted. `genericInferFnParms` runs in three steps: the receiver, if one is
   given, and every other argument, then
   the bounds (`genericInferFromBounds`), then the literals. A literal satisfies a
   slot already given by taking it, where `iexpMatches` accepts it as that type
   (the call's own check then converts it and judges its range,
   `ErrorLitRange`), else `ErrorInvType` "Inconsistent type"; it fills an empty slot
   with its own type, `i32` or `f64`, only when nothing else did. So `fill(&mut box, 8)` on
   a stack of `i64` types the 8 as `i64`, and `max(big, 6)` follows `big`, in
   either order. Only this shape defers: a literal for `&T` or `Box[T]` matches
   nothing anyway. A float literal defers the same way, and
   `second(x, 0.1)` with an `f64` or `f32` `x` types the 0.1 as `x` is. An expression of
   literals is one literal (literals.md). A type literal's values defer the same way
   (`genericInferStructParms` leaves such a literal, written by position or by
   name, to `genericInferStructLiterals`, which runs last), so `Some(5)` and
   `Pair[a: 1i64, b: 2]` agree on one type.

   **A function's name given for a type parameter bounded by a signature**
   (`p.map(pick)`) is borrowed before it is bound, as if `&pick` were written
   (`genericBorrowFnName`): a function is not a value.

   **A type parameter nothing above filled is read off where the value goes**
   (`genericInferFromExpected`; one hook for every generic). `fnCallTypeCheck`
   hands `genericSubstitute` the `expectType` its caller passed `inodeTypeCheck`
   (a declared variable's type, a return type, an assignment's left side, a
   non-generic callee's parameter, a non-generic struct's field, the branches of
   an `if`, a block's last value, and the two operand rules in [fncall](fncall.md)),
   and the hook matches the generic's *result* against it with `genericInferType`,
   as a parameter is matched against an argument. The result is a function's
   `rettype`; for a type literal or `new`, the variant's `basetrait` (`Option[T]`,
   which a variant keeps as a call of its enum over its own copies of the enum's
   parameters) or, for any other generic struct, a `Box[T]` built from its
   `genericinfo->parms` (`genericResultTemplate`). Only empty slots are filled
   (`genericCaptureType` never overwrites), so a written argument, an argument's
   type and a bound win, and in the instance loop a disagreeing argument is
   passed over (`genericExpectMode`) so the others are still matched; an
   expectation the result does not match captures nothing and the call is judged
   as with none. The step sits after the arguments and the bounds and before the
   literals take their default, in a function and in a type literal alike, so
   `let n: i64 = add(2000000000, 2000000000)` adds `i64`s. A method gets it through
   `genericMethodInstance`, and `typeLitNewCheck` for `Box(5)`. A slot still
   empty is reported by `genericMissingParms`, which names the parameters and the
   brackets to write, and the call becomes an error node, so no second diagnostic
   follows.

   **An argument that is itself a construction of a generic variant** (`Some(None)`,
   `Some(5)` wanted as an `Option[i64]`, `id2(None, 5)`) is not checked in argument
   order. `fnCallTypeCheckNode` (`fnCallArgIsCtor`) leaves it for after the other
   arguments of a generic function, method or variant, then asks
   `genericFnArgExpect` / `genericStructArgExpect` what it is wanted as: the
   parameter's (or field's) type as written, with the type parameters the checked
   arguments, the bounds, the expected type of the call's own value and then the
   literals' default say substituted into a clone of it
   (`genericArgExpect`, built as `genericClosureSig` builds a closure's signature).
   Nothing is reported by that scratch inference, and a parameter still unsaid
   gives no expectation, so the argument is checked as it always was. The
   argument is then coerced to that type, so its variant reads as the enum its
   parameter takes (`T` of `Some(T)` is `Option[i64]`, not `None[i64]`) before the
   call's own inference runs. Only constructions are reordered, never function
   calls: the order the calls among arguments are checked in is what narrowing
   sees (`narrowCallMade`). A construction that no value in it names a parameter
   of (`genericVariantParmUnnamed`: `None` of `Option[T]`), as the receiver of `==`
   or `!=`, is checked after the other operand and wanted as its type, so `None == x`
   types the `None` as `x == None` does.

   **A variant of a non-generic enum given to a generic** (`Err(Fault.SoldOut)`,
   `Ok(Drink.Tea)`, `Some(Fault.Short(3))`) is not held back but checked in its place in the order (`fnCallArgIsPlainVariant`),
   whatever calls or field reads are among its values, since a non-generic variant
   types the same wherever it is checked and narrowing must see source order
   (`narrowCallMade`; row 778). It names no type parameter of
   its own, so where the call goes may say its place is the enum: after the first
   argument loop `genericFnArgExpect` / `genericStructArgExpect` answer `Fault`, and
   `iexpCoerceIn` widens the variant to it before the call's inference reads the
   argument's type, so `E` is `Fault` and not `Fault.SoldOut`, as when a variant is
   passed to a parameter of its enum. Such a sibling says nothing of its bare type
   parameter in `genericArgExpect` (the `variants` mask), so `pair(State.A, State.B)`
   is a `State` when the place says so. With no expected type the answer is none, the
   argument is left as it was checked, and the type argument is the variant's own type.

**A generic method called on a receiver** — `h.pick(6)`, `h.pick[i32](6)` — is
instantiated by `fnCallLowerMethod` rather than here, since the method is known
only from the receiver's type ([fncall](fncall.md), "Selecting a candidate"):
`genericMethodInstance` infers from the receiver, matched against `self` as the
call will borrow or dereference it (`genericInferReceiver`), and the arguments
after `self`, or takes the written type arguments, and memoizes as a call does.
A method named bare inside its type's braces has no receiver written, and
infers from its arguments alone. A method's instance is
type checked with its owner as the walk's type, whatever type the call is in,
as a method reached by demand is. A generic method copied with its type — into
a generic type's instance, or a trait's default into an implementer — is still
generic (`cloneFnDclShell` gives the copy a `GenericInfo` of its own, sharing
the original's parameters), and `cloneFnDclFill` hooks each of those parameters
to itself while it copies, so the copy's uses of them stay uses rather than
substitutions, as a macro's copy does. So `Box[i64]` has its own generic
`pair[U]` with its own instances, `Box[i64].pair[i64]`. `genericClone` makes
the one copy that is not generic — the instance itself — and clears it there.

A trait's generic default is inherited by a type that declares the trait, and
`structCheckTraitReqs` does not compare the copy, which shares the default's
type parameters and so is told from a method the type declares itself.
A method (generic or not) the type declares itself under the name of a default
that fills no vtable slot (generic, with `where`, or `inline`) replaces the default
(the default is not copied in where the name is declared), and
`structCheckTraitReqs` accepts it whatever its signature: nothing reads that
signature through the trait. A call, direct or inside a generic function (made for
the type it is given), finds the type's own. `Zip.zip` is one (it
gives a flat `Zip3`, where `Iterator`'s `zip` would nest the pair); `ArrayChunks`,
`ArrayMutChunks` and `ArrayMutItems` keep theirs. A *field* named like a generic
default is still refused (1013), as `IterSkip`'s was: `ZipIndexed` and `Zip3Indexed`
hold their zip in `src`.
A type argument is the use's own source, resolved where it is written: `cloneNode`
clones one substituted for a generic parameter with no `selftype`, so a `Self` in it
(a default naming `Step[T, Self]`) stays the type the default was taken into and is not
repointed at the instance being made (`Step`).
An `inline` default of a trait with a body is a template too, as a generic one is:
it is not type checked for the trait (`structCheckMembers`: `Self` is the trait there,
which holds nothing by value, so a default taking `self` by value and naming `Self` in
its result, `Iterator`'s `indexed`, would be refused), not compared when a type satisfies
the trait structurally (`genericDemandMatch`), and its copy in a type that declares the
trait is type checked when a call reaches it (`structIsInheritedInlineDefault`,
`fnCallDemandCandidates`), not with the type. Made for every type it would make a cursor of
every cursor's items (`IterIndexed[T, Self]`, whose own `indexed` is a cursor of it),
without end, and would refuse a cursor whose items hold a brand (a `List` of
`&'=a mut R`) for a method nobody called. A method the type declares itself under the
name still replaces the default, as for a generic one.
Shape inference (`siInferStruct`, `siDemandMethods`, `siMakeWriters`) leaves such a copy
alone too: it does not demand or read it until a call reaches it, because a default acts on
the type only through the type's own methods, which are read. Before this (row 1141), a
`List[Uni[..]]` cursor made inference build `ListIter.indexed` and `IterIndexed.count` for
nobody's call, and `IterIndexed.count`'s body was refused (1339), so `each x in u.iter()` was
refused. Known limit: a call that does reach one, `u.iter().indexed().count()` or
`each i, x in u.iter().indexed()` over `Uni` elements, is still refused (1339): the item's
borrow of the cursor stays in the tuple, and telling it from an item borrowing the cursor's own
field (`each_indexed_shared_refused`) needs a per-function summary of what a result borrows
from (design question 58; `collection_iter_uni_indexed_refused`).
A trait's public generic method is satisfied by a generic method the type declares
itself where the two have as many type parameters and each place agrees in its
bound (names aside; a different bound or number is `ErrorInvType`, "none of what
it declares has the signature"). `structCheckTraitReqs` compares the requirement
with that method by `fnSigVrefEqual`, and `itypeIsSame` finds no two uses of a
type parameter the same — a use of one is not a type, so neither resolves to a
declaration — so `iNsTypeFindVrefMethod` hands the two methods' parameter lists
to `fnSigGenericParms`, and `fnSigReqTypeSame` matches a use of the
requirement's parameter with the use of the implementation's parameter at the
same place (`trait_generic_method_params`, `trait_typecheck_generic_method_params`).
The lists are held in statics for the one compare; `iNsTypeFindVrefMethod` saves
the pair that stood and restores it afterwards, so a compare reached from inside
another keeps the outer one's lists. No such nested path was found today
(read, not proven: `fnSigVrefEqual` calls only type comparison and lifetime
checks), so there is no test for it; the save and restore is a guard. A bound
is compared by the bound's name, so two bounds of the same name from different
modules match; that is not unsound, since the instance's own `where` check still
runs against the real trait. The opposite pairing, a type's generic method against a
trait's method that is not generic, is refused by design, as in Rust:
`iNsTypeFindVrefMethod` skips a generic candidate then, so it never fits a
bound, an `is` or a virtual reference, whether or not its signature names its
own parameter (`generic_typecheck_generic_method_bound`,
`trait_typecheck_generic_method`).

`genericMemoize` validates arity and that every argument is a type, then looks
up: **the memo key is the stored call's argument list, compared pairwise with
`itypeIsSame`, first match wins.** A miss clones. A failed instantiation returns
a `newErrorNode` rather than nothing, so the caller substitutes it and keeps
checking — `fnCallTypeCheck` has the matching `inodeIsError` guard.

**A generic named bare where a type is wanted names no type.** Only an instance
is a type, so `Box` for a `struct Box[T]` — a generic enum or trait likewise, or a
folded name for one — is refused with `ErrorArgCount` by `itypeRefuseBareGeneric`,
which `itypeTypeCheck` asks of every type it checks: a parameter, a local, a
field, a return type, a referent, an alias's target, a cast's target. The use is
then bound to `errorType`, so an alias's uses and a parameter's arguments do not
report it again. `genericMemoize` asks the same of each type argument, so
`id[Box]` is refused once, at the argument, rather than at every use the instance
makes of its parameter. Inside its own braces a generic's bare name arrives here
already re-pointed at the instance being defined (Clone, above), which carries no
`genericinfo` and is not refused; a different generic named bare there still
names its template, and is. A module's or a module trait's name is refused at
the same places, and bound to `errorType` the same way, by `itypeRefuseModule`
with `ErrorNotType`.

A **tagged trait** fans out: the base trait is cloned, then every entry of its
`derived` list, each registering into its own `memonodes`. **The base and every
variant are cloned and registered before any is type checked**, because a
variant's body may name a later sibling at the same arguments, and so may the
enum's own static function: registered only as
each was checked, that sibling was a miss, and a miss on any variant
instantiates the whole enum again, so it expanded until `ErrorInstDepth`. **The
instance's `derived` is filled with every cloned variant before the enum or any
variant is type checked**, so what a variant's body asks of the whole set sees
all of it, whether the variant is reached in turn or first from the enum's own
check: a match there on a value of the enum is exhaustive over every variant
(`ifMatchCover`), a bare pattern name finds its sibling (`castPatternBind`),
and a variant holding its own enum by value is refused as one still being laid
out (`itypeVariantPending`). The instance is checked through
`structTypeCheckEnumInstance`, whose layout lays out every variant with it —
the members of all of them are checked only after, once no layout is in flight
([Type Check](../phases/type-check.md), "Layout before members") — and which
leaves the discriminant's width
(`structSetTagWidth`) out of that check; `genericMemoize` settles it once the
instance and its variants are checked — on the first instance of the generic
only, since the discriminant node and the tag values are shared by every
instance, and measuring each would report a declared type's overflow once per
instance.

### A static function named through its generic type

`List.from(it)` reaches `fnCallTypeCheck` as a call of a qualified name use
bound to the template's member (`fnCallGenericStatics`: a function, or an
overload name's candidates, of a generic struct, taking no `self`). The type's
parameters are inferred with the function's own: `genericOwnerProxy` is a
shallow copy of the function whose generic parameters are the type's followed by
its own, with both `where` lists, over the same signature. One candidate is the
call's `gengeneric`, so its closures, branches and variant constructions get
their types from it as a generic function's do. Once the arguments are checked,
`genericInferOwner` runs `genericInferFnParms` per candidate (arguments, bounds,
expected type, literals), with the type written bare or as `Self` in the return
type standing for `List[T]` (`genericOwnerResult`). One candidate reports its own
failure; several are tried quietly, and those that fill every parameter of the
type stay. Candidates filling them differently are `ErrorAmbigCandidate`; a
parameter nothing fills is `ErrorInvType`, naming it. The type's instance is
made, and `fnCallInferOwner` rewrites the node into the path `List[X].from`, bound
by `fnCallTypeInstancePath` as a written one is. Of an overload name only the
instance's copies of the candidates that inferred it are kept (matched by where
their source is written), so one that names no type parameter does not compete.
The function's own generics are then inferred from the instance's signature as
any generic method's are. A method taking `self`, a use that is no call, and a
name inside the type's own braces are not this.

### Value parameters

**`[N: usize]` is a generic parameter whose argument is a number.** Name
resolution (`genericConstraintsNameRes`) takes a parameter whose annotation is
an integer type out of the constraints and records the type in
`GenVarDclNode.valtype`; a float, `bool` or `char` type, a second annotation
beside it, a `where` clause about it and a generic *type* declaring one are
refused (`ErrorGenValueParm`; `genericRefuseValueParms`). The parameter is
**used only as itself**: an array's size, `Array[T, N]`, or a value in the body.
`arrayTypeLower` refuses a size that mentions one inside anything else, `N + 1`
(`ErrorGenValueArith`, `genericMentionsValueParm`), because arithmetic in a type
would need two such sizes compared, which is the open question of checking a
generic where it is declared.

**An argument is a `ULitNode` of the parameter's type** (`genericValueArg`),
built whole, so it is not a type and `isTypeNode` is false of it. It is written
in the brackets, `dot[3](a, b)`, or inferred: `genericInferType` has an
`ArrayTag` case (and a `VectorTag` case, for `Vector[f32, N]`'s lane count) that matches a parameter type's array against the argument's,
captures the number where the parameter's size is a use of a value parameter
(`genericCaptureValue`; two sizes for one parameter are `ErrorGenValueClash`) and
goes on into the element types, so nested arrays and a slice of arrays give a
number each. A value parameter used as a whole type, `x: N`, captures nothing
(`genericCaptureType`).

**`genericSubstitute` takes the bracketed list of a function with a value
parameter as its generic arguments** whatever they are (an index of a function
means nothing else), and `genericMemoize` turns each into the literal or refuses
it (`ErrorGenValueArg`: not a literal, negative, of another type, too large for
the parameter's). The memo compares a number by value (`genericArgSame`), and
`genericInstanceArg` leaves it alone, having no lifetime. The clone substitutes a
use of the parameter with a copy of the literal like any argument, and
`cloneArrayNode` clones an array's sizes for it, which it had shared.

**An instance is told apart by its number in its symbol**, `L`, the number type's
letter, the value, `_`, among the type arguments (`nameType`; `dot[3]` reads
`_CINv3dotLj3_E`); `itypeInstanceTypeArgs` accepts a number among a generic
*function's* or *struct's* arguments (a macro's call of numbers has the same shape
and is not an instance). An include file spells it (`incTypeText`).

**A generic type takes one too** (struct, enum, trait; not a type alias or a
module, `genericRefuseValueParms`). `genericSubstitute` reads `Name[..]` as
arguments, a construction's parenthesized list (`FlagCtorParen`) excepted; inside
the type's own braces `cloneFnCallNode` points `Name[N]` back at the generic;
`genericInferType` takes the number from an instance's arguments; and a variant's
parameters, which are its own nodes, take the enum's `valtype` (`structNameRes`,
and the copy an extension makes). Arithmetic in a type's argument is refused at
name resolution (`ErrorGenValueArith`). A construction infers a type parameter only
from a field that is that parameter alone, so it never infers a number from its
arguments.

**A method's brackets, `s.asArrays[3]()`, are an index until the name says
otherwise.** `fnCallMethodTypeArgs` takes them as arguments only when the name
before them was noted as a generic taking a value parameter
(`genericValueFnNote`, at the function's name resolution), and then only when
the receiver's type finds a method of that name that takes one; a field of the
same name, `a.pick[2]`, is indexed as before. Asking the receiver's type means
checking the receiver, which type check does once, so `FlagRcvChecked` on the
member access tells its own check not to walk the receiver a second time. An
array or a slice has the methods of core's body `Array[T]`, found as any call on
one finds them (`fnCallSliceBodyOf`) and lowered the same way
(`fnCallLowerSliceMethod`), so `s.m[3]()` on a slice reaches a generic method of
`Array[T]` taking a number.

### Associated types

**A trait's `type Cursor: Iterator[T];` is a parameter of the trait that no use
writes.** `parseAssocType` (a trait's body, `type` a contextual word read only
before a name) appends a `GenVarDclNode` marked `FlagAssocType` after the written
parameters, creating the trait's `GenericInfo` if it had none, its bound in
`annot` as a type parameter's is, so `genericConstraintsNameRes` folds it into
the trait's `where` (`Cursor is Iterator[T]`); a bound is optional (`type
Piece;`). Inside the trait it is used as any parameter is. Every instance of
the trait is made at all its arguments, `Iterable[i64, ListIter[i64]]`, and a
type satisfies it, as ever, by fitting that instance (`structMatches`); its name in
a message leaves the associated ones out (`genericTypeNameCat`).

**A use writes the other arguments alone** (`genericWrittenCount`), `C:
Iterable[T]`, and **what it leaves out is read off the type satisfying the trait**
(`genericAssocRead`): an alias the type declares under the name, `alias Cursor
= Up;` in its body (an `AliasDclNode` in its namespace and member list, checked
where it is asked for), else the type's methods matched with the trait's as a
bound's are (`genericInferTraitMethods`, the loop `genericInferFromBounds` uses):
the method mentioning it says it, `iter`'s return type. Nothing is built: it is
the alias's target or what the method gives, a type the program declares. The
trait's own constraints are then decided at the full arguments, silently, so a
cursor that is no `Iterator[T]` is a type that does not satisfy the trait, and
`genericAssocWhy` holds why. A trait whose every parameter is associated is
written bare, `C: Holder`, which `genericAssocBareUse` turns into its use with
no written arguments wherever it is resolved as a bound or an `is` entry.

Where the type is known, the use is completed (`genericAssocComplete`) and then
checked as the instance: a clause, at the clause's subject
(`genericClauseCloneFor`, from `genericConditionValue`, which answers false where
the subject does not say them, and from the unmet-requirement report, which says
why); an `is` entry, at the declaring type (`genericAssocCompleteIs`, from
`structTypeCheck`, `ErrorInvType` where it does not). **`genericMemoize` takes a
trait's full argument list only from a completed use** (`genericAssocCompleted`,
the node being checked): one written with the other arguments alone has no type
to say the rest, which is a virtual reference's case, `&<Iterable[i64]`, refused
as not built (`ErrorAssocUnsaid`; `itypeRefuseBareGeneric` for a bare `&<Holder`),
and one written with them all by position is refused by count (`ErrorArgCount`,
as `genericTraitInstanceVet` refuses it in a bound).

**A constraint's equality, `Iterable[i64, Cursor = u8]`.** The parser makes each
`Name = Type` a `NamedValNode` flagged `FlagAssocEq`, after the positional
arguments (`parseAssocEq`, `parseAddTypeArg`). `genericTraitInstanceVet` counts
the positionals and checks the names. `genericClauseCloneFor` takes the
equalities off the cloned use, completes the associated types from the subject,
and compares each with `itypeIsSame`; a difference answers `unfit`, so a call, a
conditional member and a `#if` report it as any unmet clause. Anywhere else a use
reaches `genericSubstitute` with one, it is refused (`ErrorAssocEquality`).
`genericInferFromBounds` also reads a type parameter named by an equality off the
argument. A later bound may name an earlier one's associated type,
`B: Holder[Item = A.Item]`, because each bound is noted as it resolves.

**Generic code names it through the parameter, `C.Cursor`.** Each kept clause
whose subject is a type parameter and whose trait declares associated types is
noted (`genericAssocBoundNote`), and `fnCallNameRes`, meeting `C.Cursor` (a path,
no call) where C's bounds declare `Cursor`, rewrites it to `Iterable[T].Cursor(C)`
(`genericAssocPathNameRes`): the bound as written, copied as uses of what it names,
with the parameter as its one argument. A name no bound declares, or one two
traits each declare, is `ErrorUnkName`; a parameter whose bounds declare none
keeps the path as before. In the template the path is a provisional type
(`inodeIsProvisionalType`); in an instance, its argument substituted, it is a type
(`genericAssocPathIsType`), so the type-or-value votes the clone takes again
(`cloneTupleNode`, `fnCallHasTypeArgs`) read it as one; and its type check
(`genericAssocPathTypeCheck`, first in `fnCallTypeCheckNode`) reads the
associated type off the argument as above and stands that type in its place. It
is resolved per instance, as cloning substitutes for name resolution.

### Constraints

**Evaluated, never solved** (Principles). A clause naming a type, `T is bool`,
is satisfied by that type alone (`itypeIsSame`); so is one written as an instance,
`K is Uni[str]` or `U is Option[T]`, made at the arguments first, as a generic
trait's is (`genericClauseCloneChecked`), so that it is the type the program's
other uses of the spelling name (`Uni[imm, str]`, its default permission given).
Every other question a clause asks is
`genericTypeIs(type, trait)`, which is what `is` answers of a type:

- **The compiler's grants.** Every type is exactly one of `Move` and `Copy`
  (`itypeIsMove`); `Integer` is `i8` … `i64`, `u8` … `u64`, `isize` and
  `usize` — an `IntNbrTag`, or a `UintNbrTag` that is neither `bool` nor `char`;
  `Float` is `f32` and `f64`, `Signed` the signed integers and the floats,
  `Unsigned` the unsigned integers, `Numeric` all of those; and `Pointer`
  is every raw pointer type, `*T` whatever `T` and its permission — a `PtrTag`,
  never a reference; and core's `Hash`, a trait with a method, is granted to
  every integer type and `bool` as well (`coreIsHashTrait`; [struct](struct.md),
  "Hash"), and to an owner of `str`, `Uni[str]` and `Rc[str]` (`genericIsTextOwner`).
  `Integer || bool || Pointer` is exactly what an atomic
  operation takes (`intrinsicIsAtomicType`), so core's `Atomic[T]` requires just
  what its `AtomicValue` marker admits. `Sendable` is the thread check's, and is
  asked of the walk (`itypeThreadBound`) before anything else: it is granted to
  every type holding nothing bound to its thread, and a type declaring it is
  taken at its word only where its type arguments are `Sendable` too
  ([References](references.md), `refThreadBinds`). A borrow of the whole
  program crosses where the clause's parameter is also bounded `+ 'static`
  (`genericStaticHow`, `lifeParmStaticBounded`: the walk then runs as
  `StaticVouched`, `itypeThreadBoundHow`), the call being checked to hand it
  only global borrows ([Lifetimes](../phases/flow.md), "Named lifetimes");
  an unbounded parameter refuses every borrow. A lone `T is Sendable` that
  is unmet is `ErrorNotSendable`, not `ErrorWhereUnmet`: its message names what
  binds the argument and where it sits, which part of the borrow rule a borrow
  failed (`genericNotSendableWhy`), and says that a local's `var` is not
  what is checked. One that was met while a struct the argument reaches was
  still being laid out is noted (`genericSendableNote`) and judged again once
  type check has finished (`genericSendableCheckAll`, from `conec.c`).
- **A declaration**: the type's `is` list names the trait, or names a trait whose
  own list does (`genericDeclares`). An instance's entry for an instance of a
  generic trait (`Deserialize[List[T]] if T is Deserialize[T]`) reaches its list
  only when its type check takes the placeholder in, so an instance not yet
  checked is also answered from its generic's `is` entries
  (`genericDeclaresSelfByEntry`): the entry names the trait of the generic itself
  and its condition holds at the instance's arguments, decided with no layout.
  The struct field check for `Deserialize` (`structFieldDeserializes`) asks the
  same function and must agree with this.
- **Fitting it structurally**, only for a trait that requires something of a
  value — a method or a field. `structMatches` under `Monomorph` is the test, the
  one a trait's other uses are made by; `genericDemandMatch` first analyzes each
  requirement and each candidate the type has for it (`fnCallDemandSignatures`:
  a candidate's signature only, `fnDclSigDemand`, never its body), since
  signatures compare only once checked. Under `Monomorph` a requirement's
  `Self` is the type asked about (`fnSigVrefEqual`'s `selftype`), since the
  instance calls that type's own method: `o: &Self` is satisfied by its `o: &Self`. The
  match is otherwise exact, and a virtual reference's is exact throughout. A **marker** — a trait requiring
  nothing of a value, the compiler's own built-in traits among them — is never
  fitted: every type would fit it, so fitting it would say nothing.
- **An instance of a generic trait** (`Stack[T]` in a clause) is made at the
  arguments before it is asked (`genericClauseTrait`): the clause's trait is cloned
  with the parameters hooked to their arguments, as a body is, and type checked,
  which memoizes it as any `Stack[i64]` written in a signature, so the declaration
  test (`is Stack[i64]`) and the structural one above see the instance the rest of
  the program names. The walk it is checked under is the use that asked for the
  instance (`genericCondState`, `genericCondSite`, saved and restored around
  `genericRequirementsMet` and `genericAbsentMembers`); a condition decided with
  none, to explain a refusal, uses a fresh one. A clause whose instance could not
  be made was reported there and is unknown here. The instance is a trait with
  members, so the test is `structMatches` under `Monomorph` with `Self` the type
  asked about, exactly as for a non-generic trait; `Stack[i64]` and `Stack[f64]`
  are different traits, and a type may fit both.

**A signature bound is no trait.** A clause whose `typ` is a `FnSigNode`
(`F is fn(a: &T, b: &T) i32`, from the inline slot or a `where`) is resolved as
the signature after `&fn` is, its types naming the generic's parameters, and
vetted by `genericConditionNameRes` (refused in a condition on an `is` entry,
`ErrorUnbuiltIsCond`). At the arguments `genericConditionValue` makes the
signature as an instance written out is made (`genericClauseCloneChecked`: the
parameters substituted, the copy checked) and asks `genericSigMeets`: a function
type, or a reference to one (`genericFnTypeSig`: what a plain function referenced
is the argument as through `&F`, and by value), is satisfied by a signature that satisfies the
bound's (`fnSigMeets`: the one rule every callable satisfies a signature by, nodes/struct.md,
"A method satisfies a requirement as a subtype"), a struct by a `pub` `()` method that is not
generic and whose signature after the receiver satisfies it (`genericParensMethod`,
`genericMethodTakesSig`, `fnSigMeetsMethod`). A value held by value that is not one
layout with the bound's (a variant for its enum) is the reason given under
`ErrorFnRefByValue` (`genericSigMeetWhy`). Nothing else
satisfies it, and the receiver's permission is not asked there: where the generic takes
the parameter as `&F`, the call asks (`genericCallablePermCheck`, after the type
arguments are inferred and before the instance is made), and a `()` taking `self
&mut` is refused at the caller's argument, in the author's words
(`ErrorCallablePerm`); a `&mut F` satisfies both, and the instance's own body does the
rest when it calls the parameter. A parameter written `&<fn(sig)` names the
signature itself, and `genericParmBound` answers it too. A closure literal given to such a
parameter takes its parameter types from the bound instead: `genericClosureSig`
finds the bound (`genericParmBound`: the clause whose subject is the parameter
the argument's parameter is, or is a reference to), reads the other type
parameters off the call's other arguments (`genericInferType`), and a parameter
named only in the bound of another those settled (`T` in `[T, V RandomAccess[T],
F: fn(x &T) bool]`) off that argument's methods (`genericInferFromBounds`, as the
call's own inference reads it), and clones the bound with them
([closure](closure.md)). The refusal is `ErrorWhereUnmet`,
spelling the signature as written (`spelled`), as it comes to here
(`genericFnSigCat`) and what the argument has instead (`genericSigMeetWhy`).

**A condition is evaluated whole** (`genericConditionValue`), `||` and `&&` as
in an expression, the right side asked only where the left does not decide it,
to one of three values: true, false, or unknown — turning on a parameter not
bound here. A lone clause is decided where its subject is one of the parameters
being bound, with that parameter's argument; one over a parameter bound earlier
(its subject substituted by the clone) was decided then, and is unknown here.
Inside a `||` or a `&&` a substituted subject is asked as it stands, since
the whole is decided here. `genericUnmetCondition` finds the first condition
that is false; an unknown one is left to where its parameter is bound. So a
generic method's condition joining its type's parameter and its own, `where T is
Integer or U is bool`, is unknown when the type's instance is made — the method
exists there — and decided, as a requirement, at the method's instance.

**On a generic function or type, a constraint is a requirement.**
`genericMemoize`, on a memo miss and before anything is cloned, asks
`genericRequirementsMet`: an unmet condition is `ErrorWhereUnmet` at the use
asking for the instance — the call, the type literal, the type named — naming
the generic, the clause and the argument, or, for a condition joined by `||` or
`&&`, the whole condition (`genericConditionCat`) and the arguments it turned on
(`genericBindingsCat`), and an error node stands for the instance,
so nothing inside the generic is checked against arguments it was never meant
for. A variant answers to its enum's clauses. A type position holding the error
node settles to `errorType` (`itypeTypeCheck`), so what uses it is quiet; so
does one whose check reported something and left no type (a struct in brackets,
`Box[3]`): `itypeTypeCheck` says "Expected a type" only when checking said
nothing (judged by the error count around that one type's own check),
`arrayTypeCheck` says "Element type must be a known type" only when checking the
element said nothing, and a field
read through a variable of `errorType` is not refused again
(`fnCallTypeCheck`). A
clause naming an instance of a generic trait says why the argument does not fit
it: the false condition of an `is` entry that names the trait (`genericCondIsWhy`,
"Box is Reads only where T is Reads[T], and that is false for T = Plain"), else
(`genericFitWhy`) the first method the trait requires that the type lacks, or
has only with another signature, each spelled as the instance's types come to
(`genericSigCat`: `pop(self: &mut) Option[i64]`), then a field likewise; a non-struct
is told only a struct fits by its methods. A method the type has only as a generic
one is said so and its signature is not spelled, since it is written in type
parameters that are not types (spelling it was `ErrorUnreachable`, "a request for
the name of a node that has none"). The clause is spelled with the instance's
arguments (`Stack[i64]`), not as written. A non-generic trait's message is
unchanged. A clause naming an instance of a generic enum (`where U is Opt[T]`)
is named the same way and explained no further: an enum is closed, so a type is
it only by being it or one of its variants, never by its methods or fields. Its
methods are no requirements (spelling a whole-enum method, one whose receiver
names the enum, asks a name of a node that has none, `ErrorUnreachable`), and
its tag is no field a type could declare (`generic_typecheck_where_enum_instance`). A failed
instance is never memoized, so each use asking for it is refused where it is.
**An argument that is `errorType` is refused without a report.** A type
parameter inferred from a value whose initializer was already refused
(`let f = (a, b) => false;`, `ErrorClosureParm`, then `viaGen(f)` with
`[F: fn(a: i64, b: i64) bool]`) is bound to `errorType`, which satisfies no clause and
has no name to say so with: the message asked `inodeGetName` of it and ended in
`ErrorUnreachable`. `genericRequirementsMetIn` answers 0 for it with nothing
printed, the report that made the value bad being the one (`closure_typecheck_cascade_imm`).
The instance is still asked for, so a depth limit or any other refusal of the
request itself still reports. Among an overload set of generics, no candidate
is viable for such an argument, and `fnCallNoCandidate` makes no report for it;
a value initialized by a call that selected nothing is `errorType` too, not
of unknown type, so an unbounded generic inferring from it is not instantiated
with a parameter that has no type (`generic_typecheck_cascade_arg`).

**On a method of a generic type, a clause over the type's parameters is a
condition for the method existing.** Before an instance is cloned,
`genericAbsentMembers` evaluates each member's clauses at the arguments, and
`cloneStructNode` is handed the members that fail (`CloneState.absent`, taken by
the one struct cloned next, as `structshell` is) and copies the instance without
them: they are not in its namespace or its member list, so they are neither
checked nor generated there, and what the instance fits structurally is what it
has — `Cell[i32]` is an `Adder`, `Cell[bool]` is not, to a constraint and to a
virtual reference alike. Settled before the reservation and the clone, because a
structural clause may analyze the argument's own methods. **Except while an
argument is still being laid out** (`structLayoutUnsettled`: a struct whose
check has not ended, an enum with a variant not yet laid out, or a tuple, an
array or an instance of a generic holding one in its elements or arguments),
when whether its
values move is not yet known: `struct Node { kids: List[Node]; }` makes
`List[Node]` inside Node's own layout, and `T is Copy` would be answered for a
Node that has not yet found it moves. Then `genericAbsentMembers` decides a
member's clauses only as far as no type is asked what it is
(`genericMemberWhereNow`): a clause naming a type, `K is String` or `K is
Uni[str]`, reads no layout and is answered at once, so the member is left out or
kept as at any other time. A clause naming a trait or a signature waits
(`WhereLate`), unless the rest of its `||` or `&&` decides it. A member with one
that waits is not decided (`late`, handed on as `CloneState.late`):
`cloneStructNode` copies it and reports it beside its copy
(`CloneState.latepairs`), and `genericClone` points the instance at what waits
(`StructNode.latewhere`) and queues `genericLateWhere` as a check that reads
layouts (`structDeferCheck`), which runs once no layout is in flight and before
any member is checked. It lays out an argument no layout has reached, evaluates
the clauses, and takes the members that fail out of the instance
(`structRetireMember`: its member list, its namespace, its overload set).

**Members are read before the queue gets there.** A body can be checked inside
a layout in flight. Deciding a bound a type fits structurally (`genericDemandMatch`) used to
check its methods' bodies, wherever the instance is made — a field's type, a signature, a
global's declared type, each held as a layout in flight. It reads each candidate's signature
only now (`fnCallDemandSignatures`), so `g: Host[Svc]` with `S: Hosted` no longer checks Svc's
`turn` there (row 1103: a body checked there could call a generic method on a receiver type,
`Host[Svc]`, still an unmade instantiation, and be refused for it:
`generic_method_args_in_flight`, `meta_layout_bound_match`). Another read of an instance's
members can still reach a body in a layout, and a call
in it on `Cells[Req]`, made while Req was not yet laid out, would select a
member `V is Copy` leaves out, and check its body at Req
(`generic_global_where_member`, `generic_field_where_member`). So a read of an
instance's members decides them first (`genericLateWhereNow`, from
`iNsTypeFindFnField`, `structMatches` and `genericTypeIsHow`): it lays out each
argument no layout has reached, as the queue would, and decides them when no
argument is still unsettled, the instance no longer pointing at what waited, so
the queued check finds nothing to do. An argument in flight cannot be answered
yet, and an instance's own members are not changed while it is laid out; then
they stay undecided until the queue. `genericTypeIsHow` does not lay out an
unsettled argument while a layout is in flight, so an `is` entry's condition
naming a trait with methods, 'T is Tag', asked of such an instance inside a
layout ('Opt[List[W]]' inside the struct a variant of W holds) is answered by
what the instance declares, as for a marker trait. The `is` entries are not deferred: they are the layout. A call on the instance
that finds nothing asks `genericReportAbsent`, from `fnCallLowerMethod`, which
finds the template through the instance's memo entry and reports
`ErrorWhereAbsent` naming the unmet condition, as a requirement names it. A
generic method's own clauses over its own parameters stay uses in the copy and
are requirements at its instance.

**An `is` entry's condition decides whether the instance has the entry**, by
the same evaluation. `genericAbsentMembers` lists each `condis` entry whose
condition is not true at the arguments (an unknown counts as not true), and
`cloneStructNode` gives the instance a placeholder for each entry not listed: an
`IsMixin` field whose `vtype` is the clone of the entry's, appended to `fields`,
which the instance's type check takes in as it takes an instance of a generic
trait (`structInheritTrait`: default methods copied, requirements checked); an
entry whose own type fails there (reported already) is dropped and the others
are still taken in, since the walk is backwards and a placeholder left behind
would be a field holding a trait by value. A
trait that is a declaration is recorded in the instance's `traits` at once, and
`Move` or `AtomicValue` marks it `MoveType` at once, as name resolution marks a
declared one, so a type or a constraint asking before the instance is laid out
is answered. An entry not satisfied leaves the instance without it, and so, for Move,
copying unless another rule makes it move: the entry can add Move, never remove
it. `genericConditioned` counts a `condis` as reading the arguments' layouts, so
an instance made as a reference's target settles its arguments first. When only
a member's clause reads them (`genericConditioned` with `typelevel` set is false), an
argument that is itself an instance still waiting to be laid out
(`genericArgWaiting`: `Option[Node]` in `List[Option[Node]]`, made inside Node's
own layout) is left unsettled, and the member is decided late as it is for an
argument in flight: settling it would lay Node out inside itself. An unmet
requirement whose argument is such an instance says why
(`genericCondIsWhy`): the entry's condition is false there, or, asked for
`Copy`, an `is Move if` condition is true.

**Depth is the only cycle detector.** No mark can catch runaway expansion,
because every expansion is a fresh node — nothing ever returns to the same node.
`genericInstantiateEnter` counts and refuses past `TypeCheckLoopMax` (256) with
`ErrorInstDepth`. Past that it is the C stack that gives out, with no diagnostic.
Once it has refused, it refuses every expansion until the outermost one has
unwound, without reporting again: each level the refusal returns through would
otherwise start its next expansion down to the limit again, and one that
expands twice a level would report the limit an exponential number of times.

**A chain through the members queue is counted apart.** An instance of a generic
type has its members checked from a queue (`structCheckMembers`, drained by
`structLayoutExit`), not inside the instantiation that made it, so a method whose
signature names the type at a larger argument (`Wrap[R]` giving `Wrap[Option[R]]`)
makes each next instance with the stack back at depth 0, and `genericInstantiateEnter`
never counts it (Bug 71: endless instantiation, a segfault after minutes). Each new
instance made while another's members are checked records that one (`instfrom`),
the member (`instmeth`) and its depth (`instdepth`, `structInstanceNote`); a chain
reaching `TypeCheckLoopMax` is refused by `structInstanceNest` with `ErrorInstDepth`,
once per chain, naming its first instances, the last, and the member.

**A nested instance of its own template waits for a use (Bug 71, option D).** An
instance whose template already appears in its parent chain (`instfrom`, read through
an enum's variants to the enum) is `memlazy`: its members are not checked when it is
laid out. Only these two things check them (`structMembersUse`):
- a call of a method on the instance (`fnCallLowerMethodOn`);
- a construction of it outside the member check that created it (`typeLitTypeCheck`;
  the check that made `Wrap[Option[R]]` builds it in `lift` without needing it).

Every other instance's members are checked as it is laid out (their signatures; bodies
as "Method bodies on demand" says), and `ErrorInstDepth` stays as the backstop: a chain
that goes on by calls (a method calling `lift().deep()`) is refused at the limit as
before. Code generation skips a `memlazy` instance's members that were never checked
(`genlMemberUnchecked`), and generates those some other route checked: a method named
as a function value, a vtable slot, a closure's call, a trait-bounded call, the
instance's `final` (checked with its layout, since the drop of a local calls it).

**What goes unreported.** An error inside a member of such an instance that no call
reaches is not reported for that instance. The first instance of the chain is
checked whole and its body is the template's, so an error that does not depend on
the argument is reported there; an error that does (`self.v + 1`, fine for `i64`, not
for `Option[i64]`) surfaces only when a call reaches that instance. A use does not
release an instance made by a member check that has reported an error since it began
(`StructNode.memerrbase`, Bug 120): the program is refused, and checking each link of such
a chain only repeated the errors (`Wrap[& R]` as a receiver: two hundred repeats, half a
minute, the nesting of the type argument growing every link). The same holds for
what the members check does beyond bodies: the requirements of a trait the instance
claims, and its overload sets, are verified when a use releases it. A generic trait's
instance is always eager.

### Method bodies on demand

A generic type instance's method is cloned with its signature and `where` only (a generic
method of it without even those, see "A generic method of an instance waits for its signature
too" below; `fnBodyCloneLater`, from `cloneStructNode` when `CloneState.waitbodies` is set by
`genericClone`). So is a trait's default copied into a type, whatever the type
(`fnBodyCopyDefault`, from `structInheritTrait`, `structInheritDefaults` for a closure's
struct, and `structEnumCloneOwnMethods`). The body is cloned, checked and generated when
something refers to it. `--allmethods` sets `fnBodyAll`, and then every body is made as the
method is copied. `ir/stmt/fnbody.c` holds it.

**Which default copies do not wait.** Beside what no method waits for (below):

- one in a generic template, whose instances' copies wait instead;
- one in a library compile's own non-generic types (the root module's and its
  submodules', `fnBodyExportRoot`): the library exports them, and an importer calls a
  copy it only declares, which nothing in the library need refer to;
- an enum's `final` and every other `final`, and the names a region's or a lock's
  methods have, whatever the type declares (a copy is made before the type's `is` list is
  all taken, so what it will declare is not yet known); and a C-named default.

A trait that claims a trait, or an instance of a generic trait, holds copies that wait too,
which are never checked: they are only what an implementer's copy is made from. **A default
whose own body is not made is made first, in two steps** (`FnBodyLater.source`): the trait
instance's body (`Iterator[i64]`'s) is cloned from the template, unchecked, and the
implementer's from that. A copy made *from* a method that is still to be checked is given a
body of its own (`fnBodySource`), so that the method is not left made and never checked.

**"Has a body" is apart from "body made".** `value` stays the template's body until the
copy is made (`FnDclNode.later`), so every test of `value != NULL` (a default against a
requirement, a method an object defines) answers as before. Nothing may read an unmade
body; whatever walks `value` of an instance's method asks `later` first, and generation
stops with a compiler defect on a reference to one (`genlUnmadeDefect`).

**An imported actor's methods wait too** (row 1112; `fnBodyDeferImported`). An include file
holds an actor whole, state and bodies, but a program that imports the package never generates
those bodies: the package's own compile checked them and defines them. So in a module this
compile does not generate (`FlagGenMod` unset), each method of an actor's state, and of the
types `actor` generated, is given a `later` marked `imported` once its signature and receiver
are checked. It is no copy: `value` is its own body, and nothing queues it (a reference needs
only its symbol, so `genlUnmadeDefect` passes it). Only an analysis that reads the body checks
it: `fnBodyDemand`, from `fnBodyDemandReach` (shape inference, the `parallel each` helper's
global writes, a module `init`'s reads) or from `siBodyReady`. `--allmethods`, a trust report
and the optional warnings (`fnBodyImportedEager`) check them all, as before.

**What a later copy needs** (`FnBodyContext`, one per instance or per trait taken into a
type, and `FnBodyLater`, one per method): what made it, `Self`, the block scope, the
generic's parameters and arguments (hooked again by `clonePushState`), the clone's
declaration map (an instance's: each member of the template to its copy; a default's: what
the type's taking of the trait added, an enum's fields), the map the signature's clone made
(each parameter to its copy), and the body to copy: the template's, or the default's. A copy
made from an unmade method (a generic method's instance, a variant copied into an extension)
asks it for a body (`cloneFnDclFill`, `fnBodySource`).

**A generic method of an instance waits for its signature too** (row 1111; `FnDclNode.sigdeferred`).
A generic method (`genericinfo` set) of an instance or a default's copy is made by
`fnBodyCloneLater` as a shell: its `value`, `later` and `where` are the template's, but `vtype`
is NULL and `sigdeferred` is 1. The method is a family of functions that only a call with type
arguments uses, and a library's types hold hundreds that no program calls; the signature is the
part of its copy that clones every type it names, which is what the shell saves. `fnSigFill`
makes the signature from the instance's clone context as `fnBodyClone` does (the template's
`vtype` and `where`, cloned with the instance's map) and sets the method's declaration map.
**`vtype` is NULL, and not the template's signature, so that a reader that forgets to demand it
crashes on a NULL and does not answer with the template's types.** What reads the signature of a
method it did not just copy calls `fnSigDemand(fn)` first (a macro: nothing when `sigdeferred` is
0): `fnBodyClone` and `fnBodyMake`; `cloneFnDclFill` (a copy made from a shell); every candidate of
an overload name (`fnCallDemandCandidates`, `iNsTypeCandidates` for the conformance checks);
`genericMethodInstance`, `genericParmBound`, `genericParmTraitBound`, `genericCallablePermCheck`,
`genericClosureSig`, `genericFnArgExpect`, `genericOverloadViable`, `genericMethodTakesSig` and
`genericMatchMethod`; and the shape analysis's walks of a type's methods (`siMakeWriters`,
`siMethod`, `siAsk`, `shapeHeldRecord`). What only asks whether a method is generic or has a
`where` or a body reads `genericinfo`, `where` and `value`, which the shell has. `--allmethods`
never makes a shell (it makes every body as the method is copied, signature first).

**A body made later is flow checked against the globals its member check saw.** A walk asks
whether a `var` global could be another way to what a borrow points into, of the globals type
checked so far (`ir/reshape.h`). `fnBodyNoteCheckable` checks the method's module's globals
and counts what is noted where the body would have been checked, and `fnBodyDemand` limits
the questions to those (`reshapeGlobalLimit`). Without it a body made late would be asked
about the globals of modules checked after its type, so a program's `var` global would
refuse calls inside `core`'s own defaults.

**Not left for later**: what no reference in a checked tree names, because a drop finds it
by name (`final`) or generation does for a region or lock permission (`init`, `alloc`,
`free`, `aliasRef` and the rest); intrinsics, `extern`, compute entry points, generators,
actors' methods, and a field loop's generated methods (`fnBodyMayWait`).

**What makes a body.** The signature is checked as before, with the receiver
(`fnDclSelfCheck`), when the member check or a call demands it
(`fnCallDemandCandidates`: every candidate of an overload set). The body is made by:
- the walk of what was checked (`fnBodyDrain`): every name of a function in a checked body,
  in a global's, static's, const's or field default's value, is queued, and each body made
  is walked in turn, until nothing more is named. It runs after type check and again after
  each whole-program check, so those see every body that will exist (`conec.c`,
  `settleBodies`);
- a vtable built, which queues every slot's method and a folded method's lender;
- a type declaring `GcTraceElements` that holds a traced reference, once layouts are done,
  which queues its `gcTraceElements` and that cursor's `next` (`fnBodyTraced`);
- an analysis about to read what a function does: it makes that function's body and every
  body it names, transitively (`fnBodyDemandReach`), before answering. These are the shape
  questions (`siDemandMethods`, `shapeDemandCallees`, `skMethod`), `parFnWritesGlobal`, the
  module's init-order walk (`modReadsFollow`) and an `init`'s own flow;
- before a loan walk (`siPrepareWalk`), for every type the function could satisfy that declares
  nothing about its shape, the bodies its shape-changing answer reads: those of the methods
  that may write it, where a method lends from it.

**The independence rule**: what is refused in a made body, and every answer about a type or
a callee, is the same whichever other bodies were made. An analysis that wants a body makes
it; it never answers from whether the body happens to exist. `test/allmethods.py` compiles
the suite, the packages and a tree such as pegasus3d both ways and fails on any diagnostic
that only the usual compile gives.

**No body is checked during a flow walk** (`fnBodyFlowing`): flow analysis keeps one
function's state (its variable stack, its module's unfilled globals), and a check nested in
it would mix the two. What a walk will ask for is made before it.

**What goes unreported** is what only an unmade body would report: its errors and warnings,
instance-depth refusals reached only through it, and the `init` and `final` of a generic
module instance only it names. `shapeDeclaredCheck`, a check on a declaration alone, judges
instances only under `--allmethods`.

**Macros differ from generics in three ways**: a value argument is never type
checked in place before it is substituted or bound, an expansion is never
memoized, and the type arguments are given at the use — `m[i32](x)`,
`x.m[i32](y)`, or `three[i64]` where the macro has no value parameters — or
inferred from the value arguments where the use writes none. Written ones are
checked only for being types (`macroTypeArgsFit`: some given to a macro without
type parameters is `ErrorMacroTypeArgs`; the wrong number `ErrorArgCount`; a
value `ErrorNotType`). Brackets after the macro's name fill its first list: its
type parameters where it declares them, its value parameters where it does not
(`twice[x]`, as before). `macroExpand` substitutes the type arguments and the
`lazy` value arguments together, the type parameters first.

**What the arguments are is asked before the body is expanded**, and never by
checking an argument twice: type checking lowers and replaces nodes, and an
expression is checked once.

- **The type arguments a use leaves off are inferred from its plain
  arguments first, then its lazy ones** (`macroInferTypeArgs`). A plain argument is its binding's
  initializer, and the binding is a declaration, checked once and marked so.
  So each binding whose parameter's type names a type parameter is checked
  first, for real, typed by its argument as `let a = arg` is (marked in
  `early`), and `genericInferMacroParms` matches those types against the
  parameters' types as written by the function rule, `genericInferFnParms`
  itself (a `null` and an unsuffixed number literal wait for the others, then
  take the literal's own type; their bindings are checked with the block,
  typed by the parameter). A macro has no return type and no bounds, so
  nothing else has a say. A binding the type arguments then type otherwise is
  coerced to its parameter's type (`macroEarlyBindingsFit`; `ErrorMacroArgType`
  where it does not fit). The block the bindings head passes a checked one by.
  A type parameter the plain arguments leave open is then said by the lazy
  arguments whose parameters' types name it: each is checked as a copy
  (`macroArgTrial`, below), wanting nothing, and a second
  `genericInferMacroParms` matches the copies' types, starting from what the
  plain arguments said, so a lazy argument disagreeing with another, or with a
  plain one, is the same conflict. A copy whose type the trial alone has — a
  closure's struct, an instance made with one (`closureTrialType`) — says
  nothing, since the real argument's type is another; a type parameter only
  such a copy could say is `ErrorMacroLazyInfer`, whose remedy is to write the
  type arguments or make the parameter plain. A lazy argument whose copy does
  not check on its own is checked in place, reporting its own error, and the
  use is not expanded.
  A type parameter no argument says is `ErrorInvType` ("Could not infer the
  type parameter T of the macro m", `genericMacroMissingParms`), as is one two
  arguments say differently ("Inconsistent type for the macro m's type
  parameters"). A type parameter only ever written
  (`three[i64]()`) is never inferred. A binding that does not check reports its
  own error, and the use is not expanded. Since a closure given as a plain
  argument is checked for real, a type parameter inferred from it is that
  closure's own struct.
- **A `lazy` argument is checked against its type on a copy**, once the type
  arguments are known. `macroArgTrial` clones the argument (`cloneDclPush`, so
  a declaration inside it is the copy's own) and checks the clone inside a
  trial (`errorTrialBegin`/`End`, error.h, "A trial": its diagnostics counted
  and dropped), with narrowing's state saved and restored around it
  (`narrowFnBegin`/`narrowFnEnd`, the current facts restored inside), so the
  copy's tests, kills and hidden locals reach nothing outside it. The argument
  itself is untouched, and is checked where the body puts it. A declaration
  the copy reaches first — a function not yet checked, a generic's instance for
  the program's types — is the program's, checked loud and once, and is what
  the real argument reaches too. What the copy makes for itself — a closure's
  struct, an instance made with it — is the trial's and is never generated
  ([type check](../phases/type-check.md), "What a trial makes is not
  generated"); that is also why a copy whose type is one of those infers
  nothing.

  The check (`macroLazyArgsFit`): the copy is checked wanting
  the parameter's type with the type arguments substituted
  (`macroParmTypeAt`), and coerced to it. One that checks but does not fit is
  refused at the use, naming the parameter (`ErrorMacroArgType`,
  `macroArgTypeRefused`), and the use is not expanded; `lazy void` takes a
  block or statement that gives no value, and refuses a value. One whose copy
  does not check on its own is left to be checked where the body puts it,
  which reports it, as before. A plain argument's mismatch is the same
  diagnostic, reported by its binding's check (`varDclTypeCheck`, for a
  `FlagMacroBind` variable).

**A plain (not `lazy`) parameter is evaluated once.** `macroExpand` binds its
argument to a variable first, and the expansion is a block,
`{ let a: T = arg; body }`, one `let` per plain parameter in the parameters'
order, so the arguments run once each, left to right, before the body, however
many times the body names them, and once where it never does. The variable is
an immutable `VarDcl` of the parameter's name, its type the parameter's with the
type parameters substituted, its value the argument node itself (not a clone),
scoped one level in, as the block it heads is, and marked `FlagMacroBind`. The
parameter is hooked to it rather than to the argument, and `cloneNode` copies a
use hooked to such a variable as a use of it, keeping the use's own place
(hygiene costs nothing: the use is bound to the declaration, not to a name).
The argument is checked against the type as any initializer is, by the `let`
(`ErrorMacroArgType`, naming the parameter, pointed at the argument), and moved into the
variable where its type moves. A body that changes the variable — a store into
it or a part of it, a swap, a borrow to change it, an operator changing it in
place, a method taking `self: &mut` — is refused with `ErrorMacroParmAssign`,
since an argument the macro assigns to must be `lazy` [Jon 18 Oct]. Where no
type is in question it is refused where the macro is declared, so an unused
macro is refused too: `macroNameRes` sets `macroResolving` for the body, and
the name resolution of an assignment, a swap, a `&mut` borrow
(`refNameRes`) and an operator-assign or `<-` (`fnCallNameRes`) calls
`macroChangeNameRes`, which refuses a change whose place is a plain
parameter's own storage: the parameter, or a path from it whose every step
is concretely no reference — a field of a struct value (not a trait, not a
generic type), an element of an array value (`macroPlaceParm`,
`macroValueTypeDcl`). An operator changing in place also reaches through a
reference its operand is, so it is refused there only where the operand's own
type is such a value. Anything else waits on a type — a step that is a
reference, a type parameter, an index into anything but an array value, a
method — and is refused in each expansion where the body writes the change
(`macroParmAssignRefused`, from the permission refusals in `assign.c`,
`swap.c` and `borrow.c`). A macro with no plain parameter expands to its body
alone, as before.

A `lazy` parameter, and a macro method's `self`, are substituted whole: what
makes `twice[bump()]`, its parameter `lazy`, call `bump()` twice. It is also what
lets an argument go unevaluated: core's `assertDebug[cond: lazy bool]` puts
`cond` inside `#if #debug {...}`, so a release build never runs it.

**A parameter typed by a trait is refused**, at name resolution, as
`ErrorGenParmConstr` (`macroParmTrait`): `[a: Ordered]` or an instance of a
generic trait, the same refusal as a constraint on the macro's type parameter,
`[T: Ordered]`, since what either would accept waits for generics [Jon 26 Oct].
An enum, and a reference to a trait (`&Ordered`), are types like any other.

**`srcFile()` and `srcLine()` in a macro's body answer where it is used.**
`macroExpand` sets `CloneState.srcsite` to the use before cloning the body, and
`cloneFnCallNode` gives a call to either that place. The place is the outermost
use (`macroSrcSite`): every node cloned from a body is marked as instantiated by
the use it expands (`instnode`), so a macro used in a body climbs that chain
while each link is a macro's use. A `lazy` argument is cloned with `srcsite`
and `instnode` cleared, and a plain one is not cloned at all, so either keeps
the place it was written at and the chain stops at it: a macro passed as an
argument answers where it is written. Nothing else
in the body moves: a diagnostic about the body, `ErrorInstDepth`'s included,
still points into it. `intrinsic_srcloc_macro` pins each case.

**A macro method expands the same way, with the receiver as the first
argument.** `x.name(args)` reaches `macroMethodTypeCheck` from `fnCallTypeCheck`,
which for a member access checks the receiver *before* the arguments and asks the
receiver's type what the name binds — a macro's arguments must stay unchecked
until substituted, so the receiver is the only thing checked ahead of the
lookup. The receiver is inserted at the front of the argument list and
`macroExpand` substitutes it for `self`, as a `lazy` argument is substituted: a
body naming `self` twice evaluates the receiver twice (`self` is the receiver
expression as it is [Jon 26 Oct]). The method's plain parameters after it are
bound once, as any macro's are. The call is written with parentheses
or as the bare member (`x.name`); `x.name[i]` indexes what the member names,
except where the macro declares type parameters and what is in the brackets
are types: `x.name[i32](args)` is then its use, given them, as a generic
method's is (`fnCallMethodTypeArgs`, for a macro declared in the receiver's type
itself; one folded in from a field is not reached that way). An operator reaches a
macro method the same way, `a + b` expanding the type's `` macro `+`[self, o: T] ``
with `a` for `self` and `b` bound once (`fnCallOperatorMacro`,
[fncall](fncall.md), "Type check"); so does `!=` through a macro `==` and `+=`
through a macro `+` where the type declares no method by the operator's own
name. The receiver is checked before it is substituted, so its clone is checked
again inside the body: a node that check lowered into a tag it does not walk
again (`FldAccessTag`, `ArrIndexTag`, `TypeLitTag`, `inodeTypeCheckWalkNode`) is
passed by as complete.
Three things follow the method it stands in for. A bare `name` or `name(args)`
inside a method of the type is rewritten to `self.name…` from the enclosing
method's parameter 0, and where no method encloses it — a static function of the
type — it is `ErrorUnkName`, as a bare field is. A member access the body wrote
on `self` carries `FlagSelfRecv` on its clone (set by `cloneFnCallNode` while
`CloneState.selfparm` names the `self` parameter), which is what lets
`fnCallLowerMethod` grant the expansion a private member through the macro's
`self` wherever it is expanded; any other receiver in the expansion is judged by
the use site's function, as a receiver written there would be. And the body may not name a
member bare — `nameUseNameRes` refuses it with `ErrorBareMbr` while
`NameResState.macromethod` is set — because the expansion lands in another
function whose `self`, if any, is not this type's. A macro without a `self`
parameter is a static macro of the type: bound in the namespace, expanded by
nothing today, and `x.name` on it is `ErrorNoMbr`, as a static function would
be. A macro declared on a trait is a member of the trait alone: a trait's
expansion into an implementing type or variant (`structInheritTrait`) folds
only `FnDcl` defaults, so an enum's macro is found on the enum's own namespace,
which is what lets a `match` on its receiver see the enum rather than one
variant.

**Macros overload by repeating the name** [Jon 26 Oct]. A macro declared under
a name another macro holds in the same scope — a module (`modAddNamedNode`) or
one type's namespace (`iNsTypeAddMacro`) — joins that name's set instead of
being a duplicate: the name stays bound to the first, and `MacroDclNode.more`
chains the rest in declaration order (a type's instance, and a generic module's,
rebuild the chain as they copy their members). A name use finds the first, and
everything that expands a macro asks `macroSelect` first when `more` is set:
`macroNameTypeCheck`, `macroCallTypeCheck`, `macroCallTypeArgsTypeCheck` and
`macroMethodTypeCheck`, so an operator reaches it too. The selection is
`iNsTypeFindMethod`'s rule applied to macros: every candidate of the use's kind
(a macro method for a use on a receiver, any other for a use without) is asked,
none wins for fitting better, and exactly one must fit — no fit is
`ErrorNoCandidate` listing the candidates, more than one `ErrorAmbigCandidate`
naming two. A candidate is asked in a trial (`macroCandidateFits`), touching
nothing of the use: each argument is checked once on a copy with no expected
type (`macroArgTrial`, the same mechanism a `lazy` argument's check uses), and
the candidate fits when its parameter's type — made as the expansion will make
it (`macroParmTypeAt`), the type parameters written or inferred from the copies
by `genericInferMacroParms` — accepts that copy by `iexpMatches` with
`Coercion`, as a call's argument is matched to a function's parameter. An
argument that does not check without being told its type (`None`, a closure) is
asked of each parameter instead. A string literal is also offered as the
temporary of a type declaring `fromLiteral` (`slitBorrowFallback`), but in a
second pass, only when no candidate took the arguments in the first. The
brackets of `m[...]` with no parentheses are type arguments to a candidate that
declares type parameters and value arguments to one that does not, so
`macroSetTypeParms` is what name resolution asks. A single candidate of the
use's kind is not tried: it is expanded, and its own refusals apply. Only the
chosen macro expands, so a `lazy` argument of a rejected candidate is never
substituted. A set exports whole: a body that names one reaches every macro of
the name (`nameUseMarkOne`/`exportReachAdd`). A macro and a function under one
name are refused, `ErrorMacroMixedSet`, at the second declaration and again at
the first; a set holds all macros or all functions (whether a mix should ever be
allowed is open).

### A `#if` on a type parameter

**The conditions of a constraint, asked of the body.** `#if T is Float { .. } #else { .. }` (in a
generic function, a method, or the braces of a generic struct) reuses the `where` machinery:
a condition is the same `IsTag` clauses joined by `&&` and `||`, plus `NotLogicTag` for `!` and `!=`
(`genericConditionValue`, `genericConditionNameRes` and `genericConditionCat` handle it; `T == U` is
`T is U` for a type `U`, satisfied by that type alone). The template is name resolved once, every branch
included, so a name in any branch must exist; it is never type checked.

- **In a body**, the chain is an `IfNode` with `FlagIfHash`. `cloneIfNode` → `ifHashClone` clones each
  condition with the instance's types in place of the parameters and asks
  `genericHashCondHolds` (true, false, or unknown while a parameter remains that this clone does not
  bind), and the instance holds a copy of the first branch that holds. An integer-only call in the
  branch for floats is never type checked for an integer.
- **In a struct's braces**, a branch's members are in the template under the branch's condition and
  the negation of the chain's earlier ones: a field's `hashcond`, a method's `where`. A method's
  condition is the existing one (the member is absent from an instance whose arguments make it
  false, `genericAbsentMembersIn`); a field's is added to the same pass, `cloneStructNode` leaves
  an absent field out and sets the instance's field count to match. A field's condition is decided
  at once: the wait for a layout in flight (`WhereLate`) is not made for it, and a struct holding one
  counts at the type level in `genericMembersConditioned`. Only fields and methods carry a condition.
- **Limits.** The members of two branches share the template's namespace, so their names differ
  (an `#else` cannot redeclare the field of its `#if`). The locals of a branch are the branch's own
  block's. Not built: a module's level (a generic module's declarations), an `extern` block, an enum
  or a trait, and a condition over a region parameter (a region is no generic parameter yet).

### A `#each #f in #fields(T)` in a struct's braces

The template holds each member of the loop once (`FieldDclNode.gen`, `FnDclNode.gen`), under the spelling of
its name (`#f`, `#name("get_", #f)`), name resolved once like every member (the loop's `T` at the first member:
`fieldEachSubjectNameRes`). `cloneStructNode` makes the instance's: the fields of a loop pass by pass
(`structCloneGenFields`), the methods as shells after the written ones and filled afterwards with the pass's
hooks set. The pass's hooks are the ones a `#each` in a body uses (`fieldEachPassBegin`): `#f.type` and the
other properties are pseudo generic parameters whose `Name.node` is the field's answer while the member is
cloned, and `x.#f` is a member name `#f` that `cloneNameUseNode` turns into the field's. A generated member's name
is the field's with the loop's fixed word (`genNameFor`); a name already in the instance is
`ErrorMetaGenClash` (`structGenClash`); a written method named like a generated field, which entered the instance
first, is the same error (`structMethodFieldClash`), and the instance is then made with no methods, so no body
is checked against the field. A generated member's `gen` is cleared in the instance, so the instance is
an ordinary struct. Not built: a generated member in a plain (non-generic) struct, an enum or a trait, a static,
macro or alias, a `#if` on a type inside the loop, and a loop inside a loop. An error in a generated member's
body does not name its pass (a body's loops do, via `EachPass`).

## Flow

**Templates are never flowed** — the only `blockFlow` entry point is the tail of
`fnDclTypeCheck`, unreachable for a template. That is safe because every
function reaching generation is either non-generic or an instance, and an
instance *is* flowed: `genericInstantiate` ends with `inodeTypeCheckAny`, which
for a declaration with `genericinfo == NULL` runs the full check including flow.

A template body could not be flowed even in principle — `itypeIsMove`,
`permGetFlags` and drop selection all read a type declaration a use of a generic
parameter does not have.

## Generation

An instance's method whose body nothing referred to ("Method bodies on demand") is neither
declared nor generated (`genlMemberUnchecked`), so each object defines the methods it
refers to; a reference to an unmade one is a compiler defect (`genlUnmadeDefect`).

`genlGlobalSyms` and `genlGlobalImpl` each have two generic branches, both
walking `memonodes` with the pair stride. For a module this object does not
generate — an imported package's, whose include file carries the generic's
full body, since a generic cannot be `extern` — `genlImportedInstances` walks
the same branches and generates only the instances, private generics'
included: **every object that uses an instance defines it**, because the
generic's own package cannot know which instances its importers make. A generic
module's instances are not walked there: each is a module of the program by
generation, flagged to generate, and `genlProgram` passes the generic over.

**Linkage is the C++ template answer, in a described build.** An instance, and
every member of a generic type's instance (`dclIsInstance` — the members carry
no `instnode` of their own, so their owners are asked, up to the module, and an
instance of a generic module answers for every declaration it holds, globals
included), is `linkonce_odr` with
a COMDAT of kind `any` (`GenlShared`): the package's own instances and each
importer's are identical, and the linker keeps one copy. A compile with no
build description is the program's only object, and there an instance is
internal like every other definition; so is a *function* of an instance
in a release program (`genlInstanceIsPrivate`, generation.md "Linkage"), never
a global of one. `dclIsExported` never exports one. What a
library compile does export is each private function, global or type a
generic's body names (`DclExpandReached`), since the importer's instance calls
it. `module_build_link` links a package and a program that both instantiate a
generic function and a generic type at `i64`, and the program alone at `f64`.

**The symbol keys off being an instance**, which `nameSymbol` reads off the
node: the function's own `instnode` carries type arguments
(`itypeInstanceTypeArgs`), or its owner is an instance of a generic type. A
concrete function's path component is its identifier alone, and so is a trait
default's cloned into an ordinary implementer — its `instnode` is the
implementing struct, not a call, so it is a copy rather than an instance. An
instance's component is wrapped `I…E` around its **type arguments**, never the
parameter types, so `fn tag[T](a: i32)` at `i32` and at `f32` are two symbols;
and a generic *type*'s instance carries its arguments as an owner, which is why
`fn tally(self) i64` does not collide across instances. `nameType` spells
every argument, structural ones included — tuple, array, signature, void, the
three reference kinds, pointer — so no instance spells to nothing. The rules
are [Names and Namespaces](../../../../doc/design/names-and-namespaces.md), "Symbols".

## Hazards

- **`cloneNode`'s generic-parameter substitution re-enters `cloneNode` on a
  *global*** — the parameter name's hooked node — whose value at type-check time
  need not be what name resolution saw. Its guards are for the name being
  hooked to a `GenVarDclNode` — a template being copied, a macro's or a generic
  method's — or to a macro's binding of a plain parameter (`FlagMacroBind`),
  either of which it copies as a use.
  Otherwise NULL yields NULL silently, and an unhandled tag kills the compile.
  This one path is where an unrelated defect elsewhere becomes a hard abort.
- **A clone must clear the type check marks**, or the instance silently skips
  its own check. Eight sites do (checked 25 Nov); every other clone copies
  `flags` verbatim. A new declaration-bearing node kind inherits the bug. They
  are `cloneFnDclShell` (`ir/stmt/fndcl.c`, which also clears `DclBodyTyped`),
  `cloneVarDclShell` (`vardcl.c`), `cloneConstDclShell` (`const.c`),
  `cloneFieldDclNode` (`fielddcl.c`), and in `ir/types/struct.c`
  `cloneStructNode` twice (the struct itself, and each alias it copies) and
  `structFoldCopy` (the field copy of a fold; it also clears `IsTagField` and
  `IsMixin`); `cloneVectorNode` (`ir/types/vector.c`) clears `NameResolved` as
  well.
- **`MacroDclNode.memonodes` is dead.**
- **A generic type's own bare name is told from its instantiation by its
  arguments alone.** While an instance is cloned the template is mapped to the
  instance, and `cloneFnCallNode` undoes that only for a call whose arguments
  `fnCallHasTypeArgs` recognizes as types. A type argument it did not recognize
  would leave `Box[...]` headed by the instance, which is no generic, and read
  as a literal of this instance.
- **`CloneState.structshell` is taken by the next struct cloned**, whichever it
  is. It is set only for a generic type's own clone, whose root is that struct.
  `CloneState.absent` is set and taken the same way.
- **A member absent from an instance can still be named by a member present
  there.** A present method naming an absent one bare is the generic's own
  mistake. A method is rewritten to `self.name` and found missing on the
  instance (`genericReportAbsent`); a static function's name use was bound by
  name resolution to the template's member and, with no copy to map it to, still
  names it, which `nameUseTemplateMember` reports as `ErrorWhereAbsent` when the
  use was copied into an instance of that generic.
- **A `where` list's nodes are expression nodes that are never checked as
  expressions.** Its clauses are the `IsTag` nodes a runtime `p is Mobile`
  makes, and its joins the `LogicNode`s of `&&` and `||`; only name resolution
  (`genericConditionNameRes`) and the evaluator read them. A walk that type
  checked or generated one would take a compile-time question for a runtime
  test.
- **A struct fits a trait structurally by its declared methods, a number type
  by its built-in ones** (`genericNumberFits`, `iNsTypeNumberMeets`): `<=>`,
  `cmp`, `==`, `+` and the rest in corenumber.c. The number's methods hold the
  number by value and a trait must write `&Self` (Error 1069 refuses `Self` by
  value), so for number types only a by-value parameter satisfies a requirement's
  reference to `Self`, and the call reads the referent. This is interim: the
  general fix is a by-value `Self` in traits (which `Digester.finish` also
  wants), and the branch can then go. It is not widened to Copy structs. A
  trait that requires no method of a value (a marker, or only static functions)
  is satisfied by a number only by the compiler's grant, so `T.make(x)` through a
  type parameter whose argument is a number (other than `from`) is still
  refused (fncall.c, "a number type has 'from'"). `fnSigReqTypeSame` also reads
  a requirement's default-permission `&Self` as `imm` where `Self` declares
  Immutable (`str`), as an unwritten permission to such a type is.
- **A number's `cmp(a, &b)`** is the three-way `<=>` with the second number read
  through a reference (a `CmpIntrinsic` whose second parameter is a reference;
  genlexpr.c loads it), so `a.cmp(&b)` in a generic body bounded by `Ordered`
  reaches it. bool has neither.
- **A clause naming a generic trait's instance type checks and instantiates
  while the evaluator runs**, so evaluating a condition can instantiate other
  generics and re-enter `genericRequirementsMet`. Whatever it keeps for a
  use (`genericCondSite`, `genericCondState`) is saved and restored around the
  call, never cleared; a loop over a list in the evaluator must not share its
  counter with an inner loop (`nodesFor` counts down in `cnt`).
- **A bounded generic's body is checked against the argument type, not the
  trait.** In `drain[T, S: Stack[T]]`, a call `s.push(v)` is judged in each
  instance by the argument's own method, which the constraint has already shown
  to have the trait's signature at those arguments. A call of a method the trait
  does not declare is accepted whenever every argument happens to have it.
- **`Self` is read as the implementer only where it is written `Self`.** The
  requirement's type is compared as written (`fnSigReqTypeSame`), through a
  reference, pointer or slice, so a requirement naming its trait outright means
  the trait, and an alias of `Self` is not seen through.

## What lives elsewhere

- Instantiation scheduling, depth bounding, and why the marks cannot police it: [Type Check Phase](../phases/type-check.md), "Generics and macros"
- Hooking, and what a pushed table scopes: [Name Resolution](../phases/name-resolution.md), "Hooking"
- Symbol spelling: [Names and Namespaces](../../../../doc/design/names-and-namespaces.md), "Symbols"; its lowering, linkage and COMDATs: [Generation](../phases/generation.md)
- Cloning a struct, and the `Self` rebinding: [struct](struct.md)
- A generic module — what it may hold, how a path through an instance is
  collapsed, and where an instance runs its `init`: [module](module.md),
  "Generic modules"
