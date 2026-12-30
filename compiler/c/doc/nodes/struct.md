`StructNode` is one node for **struct, trait and enum**, distinguished by three
flag bits. It is also the compiler's most consequential node: field layout,
method sets, trait inheritance, concrete enrichment, the closed variant family,
vtables and drop functions all live here.

**The three kinds in one sentence each.** A **struct** is a record of fields. A
**trait** is an open abstraction: its implementers are declared beside it, name it
with `is`, and may live in another module, so nothing can number them. An
**enum** is the closed family: its variants are declared inside it, so the
compiler owns their layout — a discriminant, the enum's own fields spliced into
every variant, and, unless the declaration writes `@unsized`, padding to one size.

**A trait is a modifier on a kind, not a kind of its own.** `struct trait X`
declares the abstraction of a struct, and `trait X` means exactly that — one
node, one flag, and the same declaration either way. The word it modifies is what
says which **family** the abstraction serves, which is what the kind-match rule
needs: a struct composes a struct or a struct-trait, and an actor will compose an
actor or an actor-trait. So no trait declaration carries anything to say which
family it is for, and nothing is inferred from what it declares. `mod trait` is
the module's abstraction, built as a node of its own, `ModTraitNode`, which
[module](module.md), "Module traits", owns: a module has functions and globals
rather than fields and methods, and one instance, so it shares this node's
cloning of defaults but none of its layout. `actor trait` is the actor's
abstraction, built by the parser as ordinary declarations, a trait among them
([parse](../phases/parse.md), section 6, "It generates an actor trait's
declarations"). `enum trait` is refused, and that absence is the one below.

**At a glance.** `parseStruct` does a great deal — tag synthesis, the placeholders
an `is` list becomes, variants in both of their spellings, tag numbering, generic
parameter copying. Name resolution builds the dictionary whole: it inserts `Self`,
gives an enum its equality, takes the default methods of every abstraction the
type's `is` list names, splices an enum's fields into its variants, takes
everything a concrete `extends` base has, and only then resolves the method
bodies, so an inherited member may be named bare. Type
check indexes fields, computes infectious flags, settles the discriminant's width,
verifies that the fields the abstractions require are declared here, sets
`TypeChecked` **before** methods, verifies their method requirements, then
synthesizes a drop function — an enum's, dispatching on the tag, once its
variants are laid out. Generation lowers to a named LLVM struct, or to
padded variants, or to nothing at all.

*Provenance: read from source.*

## Principles — [derived]

**A subtype relationship is asserted, not noticed, and it is asserted with
`is`.** A concrete type says in its own declaration that it complies with one or
more abstractions, and the compiler verifies the compliance there. ▸ **That is the
only way to comply with an abstraction that has nothing in it to notice** — a
marker trait is empty, so no structural match could distinguish a type that
carries it from one that does not, and only a declaration can say. The
compiler's own marker traits are the plainest case: `RegionRef`, and `Move` and
`Copy`, which it also grants from what it infers ("Move and Copy", below). ▸ And
it forces conformance at the moment of declaring rather than later at a use.
**Structural conformance stays**, and the two coexist on purpose: what `is` adds
is the assertion and the check, not the capability.

**A trait contributes no fields.** What a trait's fields state is a *requirement*,
which the declaring type satisfies by declaring them itself — the same names, the
same types, in the trait's order, beginning at position 0. ▸ **That positional
prefix is what makes a plain reference to the trait a view of the type's own
storage, and a by-value coercion to a same-size base a pure recast** — no
conversion, no copy. ▸ **Forbids** an inheritance model where a base's fields may
sit anywhere in the derived layout, and forbids a type relying on a trait to
declare its state for it.

**Only the first abstraction named may require fields**, since only one of them
can hold position zero, **unless a later one requires exactly the first's** (same
names, types and order: a diamond, where two traits each `is` a third and repeat
its fields; `structTraitFieldsSame`). One that adds a field of its own wants a
different prefix and is `ErrorIsaMulti`. ▸ **Settles** that any number of abstractions may be
named: a field two of them wanted is declared once, so no contest between two
traits' field orders can arise. ▸ A trait is held to the field requirement exactly
as a struct is, because a field has no bodiless form — declaring it *is* the
compliance, where a method may be declared without an implementation and so passed
on. So the prefix holds at every hop by induction, and the check compares against
the base's own field list alone.

**The one field splice left is the enum's.** An enum owns its variants' layout, so
its fields — the discriminant among them — are cloned into every variant, which
declares none of them. ▸ **Forbids** giving a variant a base of its own: its
relationship to its enum is membership, not is-a conformance. ⚠ *That refusal is
Penny's default from the enum build, not Jon's ruling* [Penny 22 Sep], standing
unless he objects. Open traits it may name with `is` (below).

**A variant may be declared as a type.** `Ok(i32)` in an enum body, alone or as any
item of a comma-separated variant list, `SoldOut, NoSuchCode(i32)` (a name and a
type in parentheses; a name and a type after a `:`, `time: datetime;`, is always a
common field, whatever its case, and so is a name and a tuple type, `t: (A, B);`,
so a tuple variant will need a spelling of its own) is parsed into the variant a struct would be with
one field, and nothing marks it but that field's name: `payloadName`, `(payload)`,
which no source can spell. `structIsTypeVariant` and `structTypeVariantField` ask.
Layout, construction (`Ok(5)`), the nullable-pointer test, finalizing and
extension all see a one-field struct variant, so none of them knows the form. ▸
**Forbids** the form in an enum with fields in common (`parseCheckTypeVariants`,
`ErrorTypeVariant`): such an enum names everything it holds. What the field holds
is reached by a pattern that binds the variant (`castBindProject`,
[cast](cast.md)), never by name. Core's `Option` and `Result` are declared so.

**An enrichment adds methods and no fields, and that is what makes its values
and its base's interchangeable.** A type declared with `extends` over a concrete
base takes the base's fields as its own and adds methods of its own; it declares
no field, so the two have one representation and values of either substitute for
the other, in both directions, at no cost beyond a recast. ▸ **The DECLARATION is
the licence and identical representation is only the argument for why the licence
is sound**, so two types that happen to look alike and named no base stay
unrelated, and nothing lifts through a container: `Pair[Gauge]` and `Pair[Meter]`
are two instances of one template, neither of which extends anything. ▸
**Forbids** structural typing between concrete types, and forbids an enrichment
overriding what it took — one value would otherwise mean two things, depending on
which of the two names reached it.

**An enum that extends another holds copies of its variants and substitutes for it
in neither direction.** The extension's set is its own copy of each of the base's
variants — at the same tag values, each a declaration of its own — followed by the
ones it adds. ▸ **Forbids** substitution in either direction: adding variants to a
set makes a *supertype*, the reverse of the direction every subtype relationship in
Cone runs, and Cone does not take that direction. ▸ **Settles** that a match on the
base stays exhaustive over the base's own variants, which is what the whole closed
family rests on: a base-typed value can only ever hold one of them. ▸ Membership is
one enum per variant: `Colors.Red` is a value of `Colors`, and the extension's copy
`RichColors.Red` a value of `RichColors`.

**Each enum lays out its own set, so neither constrains the other.** ▸ **Settles**
that an extension may add a variant larger than anything its base holds, may differ
from its base about `@unsized`, and never changes the base's layout: an
`Option`-shaped base keeps the bare-pointer layout whatever extends it. ▸ **Forbids**
only what the two still share: the discriminant's type node, so an extension may not
widen it, and — narrowings rather than principles — a requirement or a common field
of its own, since the first would need every copy to implement it and the second
would move what the copies' methods read.

**An enrichment is inside its base's encapsulation boundary; its own clients are
not.** It is acting as the base, which is what declaring the base verifies, so it
reads and writes the base's private members and the names it takes keep the
base's visibility. ▸ **Settles** the asymmetry with a field's fold, which admits
only public members through a public field: the folder is a *client* of the part,
and an enrichment is the *whole*. ▸ ⚠ **What it costs is the fragile base
problem in a new place**: the base's author can no longer change the
representation without breaking an enrichment they cannot see. The coupling is
taken knowingly and SemVer is the protection, which holds because two versions of
a package may coexist in one binary; the residue is that renaming or retyping a
private field at the same size is invisible to everyone but an extender, so a
type that may be extended has its representation in its contract. That is a
documentation obligation and it is discharged in
[mod-extensibility](../../../../doc/manual/mod-extensibility.html).

**The module is the privacy boundary for a type's members, as for its names.** A
member not `pub` is private to the module that declares the type
([mod-namespaces](../../../../doc/manual/mod-namespaces.html#typens), "Types and blocks are namespaces too"):
every function, method and type of that module, in any file of its folder,
reaches it through any value of the type — a local, a parameter, a field, a
borrow written out — as the type's own methods do through `self`. A sister, a
submodule and the parent are other modules. One boundary serves names and members
alike, so the code that sees a type's private state is decided by where it is
written, not by a list the type declares; a type that needs isolation from its
neighbours is given a module of its own. An enum's variants are in its module,
so every variant, the enum and the rest of the module see each other's privates.

The code is judged by its owner's module: the function being checked
(`pstate->fn`), or, where there is none — a field's default — the type being
checked (`pstate->typenode`), and the module is the nearest one its owner chain
reaches (`dclInfoGetModule`). So a generic type's instance, a generic function's
instance, an anonymous function and a closure each see what the module they were
written in sees. The one widening past the module is an enum's extension, inside
its base's boundary wherever it is declared: code in the extension's braces sees
the base's privates, and its base's variants', through any value
(`structEnumSeesPrivate`). The mechanism is `structSeesPrivate`, asked by
`fnCallLowerMethod`, by the type literal's private-field check
(`typeLitStructReorder`, its caller and `genericInferStructParms`) and by a
construction through a private `init`.

A call to `isTrue` that a condition's coercion to `bool` injects (`iexpCoerce`)
is lowered with the state of the check under way (`iexpCoerceState`, set by
`iexpCoerceIn`; a condition arrives through `iexpCoerceCondition` or
`iexpTypeCheckCoerceCondition`), so it reaches a private `isTrue` as an explicit
call does: from the module that declares the receiver's type. A variant's value
reaches its enum's whole-enum `isTrue` (`iexpMatches`).

**A `pub` field of a `pub` type names no type private to its module**
(`ErrorPubFieldPrivType`, `fieldDclNameRes`). Such a field is reached from
outside the module, so code there would hold values of a type it cannot name and
reach into them. The field's type is walked through references, pointers,
arrays, tuples, type arguments and aliases; a variant answers for its enum. A
private type's `pub` field is left alone: nothing outside names the type to reach
it, short of a signature, which is not checked.

**Composition is compile-time flattening; polymorphism moves out to traits.**
The author's term is **delegated inheritance**: a field's `use` clause folds
members of the field's type in as names of this type, reached through the
field, with no forwarding method generated. It is *the same name-folding* a
module fold does — see [Modularity](../../../../doc/design/modularity.md), which owns that
symmetry as an aim. ▸ **Forbids** "pure composition plus extra magic", which is
how the note describes conventional inheritance.

**A type's namespace and a module's are the same machinery, and the two folds
differ in exactly one place.** Measured by building the type side: the
namespace insertion, the collision rule and the aliasing are one operation, and
the binding node — the alias — serves both. What differs is what the binding
holds. A module fold binds the declaration itself; a type fold binds a copy of
a field, or an alias whose *use* has a receiver to shift, because only a type
fold reaches its target through a value. ▸ **Settles** that the module work
reuses the alias node unchanged and never calls the receiver rewrite, and
**forbids** each layer inventing its own namespace rules. [Names and
Namespaces](../../../../doc/design/names-and-namespaces.md) owns the rules themselves.

**A fold grants names, and nothing else.** A folded method counts toward
structural conformance with a trait, because conformance is a question about
names and signatures; a folded field satisfies no field requirement, because it
is a name for storage inside another type's value; and a fold grants no
subtyping to the field's concrete type, since subtyping in Cone is between a
concrete type and an abstraction, never between two concrete types. ▸
**Forbids** the flat constructor the old reference page offered for `use *`,
and any layout rule that would put a folded field at a position.

⚠ **The layout consequence is a hazard, not a free lunch:** an enum splices
fields in *at a position*, so adding one shifts every later field index in every
variant and positional type literals move with it. Adding one to a trait is the
same hazard reached differently: it is a new requirement, so every implementer
must declare it, and inserting it rather than appending moves every field after it.

## Jon's rulings and reasons — the type-composition session, 22 September 2026

The principles above are read from source. These are the rulings behind them, in
Jon's words, from the session that designed them (its conversation record is the
planning corpus's `WI\type-composition-mixins.md`). A principle above that has no
ruling here is the build's, and the ⚠ marks above name the ones that are Penny's
defaults.

**The cut is static against dynamic, not where the clause sits** [Jon 22 Sep]:
*"every part of name folding that deals with static information, one-time
information, is pure name folding. That's all that it is. But then when we get to
places where the values can change dynamically, and the functions depend upon
those dynamic values … that's where we have a little bit of extra logic."*
**Ownership follows it, static aliasing and dynamic replicating**: *"the fields
are never accessible by another type. This is important: the fields and methods
with receivers are always referencing their own (type's) version of the field.
Only static name-folding preserves the original owner."* **A number type is on the
dynamic side**: *"A number type is arguably a struct with one field. So it is
really not static at all."*

**The kinds must match, so traits are kinded** [Jon 22 Sep], for a type-body fold
and not a field's: *"An actor can't fold in a struct and a struct can't fold in an
actor… we're not folding apples into oranges"*, and *"we'll have different kinds
of traits for different kinds of types."* **So `trait` modifies the kind.** He
proposed `struct abstract` (*"traits are already represented by a struct node
anyway — it's literally just a flag"*) and replaced it the same session: *"Can we
keep `trait` by itself? … use `trait` instead of `abstract`… I don't think people
are going to know what that means."* `mod trait` was admitted because *"we will
have traits on modules, and that's coming in the not too distant future."*
**`enum trait` stays refused** [Jon 23 Sep: *"Let's keep it refused."*]: an
abstraction exists to treat different concrete things uniformly, and an enum and
its extension substitute in neither direction, so there is nothing for one to
abstract over. **A trait may declare `is` against another trait** [Jon 22 Sep:
*"I see no reason a trait can't be is-a to another trait. Sounds positive to
me."*].

**Two base relationships: `is` on an abstraction, `extends` on a concrete type.**
The keyword was settled as `is` the same evening [Jon 22 Sep]. The reasoning
recorded with it is Penny's [Penny 22 Sep; his own words for it were not found
in the session transcripts, checked 25 Sep]: the `is` that asks
a value's variant at run time (`p is Mobile`) asserts a type's relationship at its
declaration, and a generic's `where T is Comparable` asks it a third time — one
predicate over two kinds of operand, and a net deletion, since `is` was already a
keyword. `mixin` retired into it on 25 Sep [Jon 25 Sep]. He refused the claim that `extends` had nothing left to assert — *"I think it is
important. And I think it's important for two reasons."* **is-a is nominal**: *"we
are establishing a subtype and we're establishing it nominally, as opposed to
structurally… there is an is-a relationship here. That's crucially, crucially,
crucially important."* A trait's default is the fallback, not an override: *"if I
fail to implement something that the trait defines, you get the trait's
implementation for free."* **A trait contributes no fields**: *"We only copy over
method implementations. So the concrete type can't rely on the trait having
defined the fields for it. It has to define the fields. And if the trait defined
the fields, then they have to comply."* **In order, at position zero**:
*"absolutely field order is necessary in is-a and they need to be at position
zero."* **Only the first trait may require fields**: *"only the first can have
fields, and none of the rest can. Only the first, and it might not be at all."*
**Why a nominal assertion must exist at all**: *"An awful lot of traits are really
not field values at all. In fact, they're just testable invariants… There's no
such thing as a structural match to a trait that doesn't have any methods,
doesn't have any values… people have to nominate it"*; and a declaration forces
conformance *"at the moment that you're declaring it and not afterwards when
you're checking it out."* **A type may do both**: *"a type can both extend and
is-a. That makes sense to me."* The thesis beneath all of it — subtypes are always
abstractions, never concrete — is in the corpus's
`Ruminations\inheritance-folding-and-extensions.md`, in his words.

**`extends` is a starting point that adds methods and overrides nothing** [Jon 22
Sep]: *"I don't want to allow any overriding… Everything comes in."* *"No, floaters
CAN touch fields. Its floater methods can touch fields. It just may not ADD
fields."* **Two distinct types, substitutable both ways**: *"it's not one type.
They're still two distinct types in the system"*; *"They're not subtypes, but they
are structurally equivalent… I could structurally substitute them the other
direction as well."* **The declaration is the licence**: *"Structurally equivalent
is not valid for two unrelated structs. The fact that I'm able to do it with an
extends is because the extends specifically says this is the base. That's what
relates them."* **Nothing lifts through a container** — he proposed a recursive
check and withdrew it within the hour: *"I tried to make something more
sophisticated than I could… I'm trying to keep the language simple, but with some
nice flexibility options."* **Inside the base's boundary**: *"it kind of lives in
that quote unquote protected world… we are acting as if we are a float."* **The
coupling is taken knowingly and SemVer protects it**: *"if I add fields, that
should automatically be a new version, and as long as I stay constant to the old
version, there's not an issue"*; *"extending fields should be a version change…
It should be very deliberately done"*; and against making the base opt in, *"I
don't know how making the base opt-in matters. That visibility is happening
because the base is effectively the same."* **Siblings** are what the construct is
for: *"other modules that also said that same type was a base… I'm building a new
one flavored by all these others, but the uses that I've added to it are based on
the same thing."* A sibling may not add fields — *"I think that gets too
complicated real fast… a restriction for now"* — and is inside the base's
boundary too, from which a chain's transitivity follows: *"transitive down a chain
is kind of meaningless. It's just true… The base cannot see the enrichment and
does not know it exists… At least let's start there."* Chains were confirmed [Jon
23 Sep: *"Chains sound good to me… let's make it so."*]. **`inherits` is gone**:
*"if somebody wants to do inherits, then they create fields of all the types that
they want to inherit and then use the `use` statement on it"*; *"It's gone for
now… I think it's a cleaner, simpler solution all the way around."*

**`trait` is open and `enum` is the whole closed family** [Jon 22 Sep]: *"Cone
should only use trait for open and compliance, and it should use enum for both
closed varieties, where the only difference is in effect a same-size
characteristic."* His brief for it: *"I really like an enum built out of structs…
But I also want numeric-based enums to be super easy to define."* **A numeric enum
is closed too**: *"the numerical enum isn't effectively open. It's a closed
construct either way."* A payload is *"implicit fields in the variant"*, which is
where same-size matters. **Same-size is the default, because graphs go to open
traits**: *"IR is not going to be an enum… The moment you go to a graph, you no
longer want same size."* **No flat form**: *"for open, which is what trait does,
flat's fine. For closed, I think we're better off having everything together in
one place."* **An enum is extendable**: *"we want to be able to create a new enum
that extends an existing enum by adding more variants. We want that. Absolutely,
100%, we want that."* **Multi-level enums were struck** [Jon 25 Sep]: a variant
holding a field of another enum type is enough — *"what we have is good enough…
if I think of something else the language needs… I'll raise it then."*

**Extending an enum may not cost what it extends** [Jon 23 Sep]: *"I don't think
that extending Option should have any impact on Option whatsoever. That doesn't
make sense that a downstream extension should ever rule out the upper one from
working properly."* So each extension holds its own copies of its base's
variants; an interim guard was dropped — *"Why not just do all of the work in
dependent order?"* — and a generic enum extends and is extended because *"I
thought that was part of the whole reason of us doing this is to obtain the full
value."* A variant is named through its enum — *"enums should stay qualified
unless you specifically say otherwise"* [Jon 22 Sep] — and the declaring module
gets no exception [Jon 23 Sep: *"Keep as built, no exceptions."*].

## Shape

| Field | Meaning |
| --- | --- |
| `nodelist` | ordered **methods, static functions, macros, statics, aliases and consts** — never fields. Every walk of it that reads a `FnDclNode` — the vtable, the subtype comparison, trait default folding — checks the tag first, skips a `MacroDclTag`, and on a trait skips a **static function** too (see below). A `ConstDclNode` (`iNsTypeAddConst`, only in a struct or an enum, not a trait; a generic type's instance clones its own, `cloneConstDclShell`) is folded at every use and has no symbol, so generation and the vtable walks pass it by; its initializer is checked when the type is, or by the first use that reaches it (`owner`, set by `iNsTypeAddConst`, gives the walk state) |

⚠ **A static function of a trait is the trait's own, and four walks of `nodelist`
have to say so.** `FlagMethFld` is what distinguishes it: no `self`, so there is
no receiver to specialize, nothing to dispatch on, and nothing about the shape of
a value for it to assert. It is **not** folded into implementers
(`structTypeCheck`), **not** a vtable slot (`structMakeVtable`), **not** a
requirement a subtype must satisfy (`structMatches`), and — unlike a trait's
methods, which the implementers own clones of — **it is generated here or
nowhere** (`genlGlobalSyms` and `genlGlobalImpl`, and for an instance of a
generic trait or enum `genlGenericInstanceSyms`). Miss the last and
`Trait.name()` calls a null, or, in an instance, `genlGlobalImpl` generates a
body for a function that was never declared and the compiler crashes; miss any
of the first three and every implementer stops conforming the moment a trait
declares one. It is reached as `Trait.name`, and an implementer or variant
cannot name it at all: `trait_nameres_static` pins both spellings,
`trait_success` the call, and `enum_success` a generic enum's.

The converse holds for a **method**: the implementers' and variants' clones are
the only copies generated, so the trait's or enum's own is reachable by no
path. `Trait.name` or `Enum.name` naming one — called with a receiver, borrowed,
or through an overload name with a method among its candidates — is refused by
the path collapse with `ErrorAbstractMeth` ([fncall](fncall.md), "The path
collapse"); without that the call loads a null. `trait_nameres_method_path`
pins it.

⚠ **A generic method costs a trait its virtual reference, and `structMakeVtable`
is where that is said.** A vtable slot holds one machine signature and a generic
method has one per instantiation, so no slot can be filled from it. This is a
generic method that is *required*: a generic **default** (one with a body), a default
with a `where` clause and an `inline` default are no slot (`structMakeVtable` passes
them by; an **enum's own** `inline` method is a slot, since a call on a value of the enum
goes through the vtable by its tag, and `genlVtableInlineFn` fills each variant's with a
function expanding the method), since each is cloned into the types that declare the trait and reached
through them, and none has a symbol for a slot to point at or exists for every
implementer. A trait's own check passes a generic default by too (`structCheckMembers`):
its signature, which may name `Self` in a type held by value (`Step[T, Self]`), is made
for each type that declares the trait, where `Self` is that type and no longer the trait;
the structural fit of a bound passes the defaults by (`structMatches`), so a type with
the required methods fits and gets the defaults only with `is`. The slot is
counted anyway, which leaves a requirement no type satisfies and every coercion
to `&<Trait` refused: `structMapVtableImpl` fails on it without comparing
signatures, which are written in type parameters rather than types; `ErrorGenericVtable` names the method at its declaration in
the trait, once per trait, when the first virtual reference to it asks for a
vtable. A **private** generic method and a generic **static** function are
neither slots nor requirements and cost the trait nothing.
`trait_typecheck_vref` pins all three, and
`doc/manual/mod-substitution.html#restrictions`, "What a virtual reference cannot reach", is the rule.

⚠ **The vtable holds a trait's public members only, so a private one is never
dispatched.** `structMakeVtable` gives a slot, and a `vtblidx`, to each public
method with a receiver and each public field that is not the tag; a private
member is neither a slot nor a requirement an implementer satisfies, and its
`vtblidx` is never written. Module-wide privacy still lets the trait's own module
name it through a virtual reference, or call an enum's through a plain reference
(dispatched by the tag), so the use is refused where it is written
(`fnCallPrivateVtable`, `ErrorPrivateVtable`; [fncall](fncall.md)) and never
reaches generation. Making the virtual reference is not refused: one that reaches
only public members is sound. A private method is still reached through `self`
in a default's copies, where `self` is the implementer, and on the concrete type.
An implementer's member fills a slot whatever its own visibility, for the code
that can name it (next paragraph): `structMapVtableImpl` compares names and
signatures only, and the visibility test is separate.
`trait_typecheck_vref_private` pins the refusals and `trait_vref_private` what
runs.

⚠ **A private member of a type satisfies a trait's requirement only for code inside
the module declaring the type.** A member not `pub` is private to that module
(`structSeesPrivate`), and a structural fit is a discovery the asking code makes,
so it counts only what that code could itself name through the type.
`structMemberHidden` is the test, and it is asked in each place a fit is made:
the field and method loops of `structMatches` (the generic bound, `where T is
Trait`, a generic type's `where`, and the plain reference to a trait whose fields
lead the type), and `structVirtRefHidden`, which `refvirtMatchesRef` asks after
`structVirtRefMatches` has said yes, so the vtable's implementation list, which
is the same for every asker, is left alone and a view the type's own module made
still works from outside. **Which code is asking** is `inodeCheckState`, the
`TypeCheckState` of the innermost `inodeTypeCheck` running, because a type
comparison is handed none; outside a type check, or with neither a function nor a
type in it, nothing is hidden and the check that made the fit stands. A type that
declares the trait (`structDeclaresTraitTree`: `is`, through a trait naming it, or
as a variant) has asserted the fit and is never hidden; an enrichment declared in
the asking module is inside its base's encapsulation, so the members it takes
across are that module's own. A refusal is `ErrorPrivateMatch`, with
`structPrivateWhy` naming the member where the cause is privacy alone (the same
fit holds when no code is asking): from the coercion sites (`iexpMismatchMsg`, a
call's argument, a variable's initializer, a return) and from the unmet bound
(`genericRequirementsMetIn`). `trait_typecheck_private_match` pins the refusals
and `trait_private_match` what still fits.

⚠ **A generic's bound is asked from the generic, not from the use instantiating
it.** The body is the code that reads the field or calls the method the trait
names, and a private member is nameable only inside its module, so a type that
passed the bound from where the use sits (the type's own module) would fail in
the body with `ErrorNotPublic`. `GenericAsker` (generic.c) stands the generic in
as `inodeCheckState` (a function's `fn`, a type's `typenode`) wherever its
conditions are decided: `genericUnmetCondition` takes the generic, `genericEntryValue`
does the same for an `is` entry's condition, and `genericRequirementsMet` holds it
across the refusal's words too, so `structPrivateWhy` asks the same question the
decision did. A type in the generic's own module keeps its privates for the bound
whoever instantiates it; one from another module is refused (`ErrorPrivateMatch`)
at the instantiation, from the type's own module as from any other. Pinned by
`trait_typecheck_bound_privacy`, `trait_typecheck_bound_privacy_back` and
`trait_bound_privacy`.

⚠ **A type declaring the trait with `is` passes the bound, so the body must name
its private member.** `structMemberHidden` never hides a member from a type that
declares the trait (`structDeclaresTraitTree`), so such a type satisfies a generic's
bound from every module, and the generic's body, an instance cloned with that type
for the parameter, then calls or reads the member through it. The member lookup of
`fnCallLowerMethodOn` refuses a private member to code outside the module
(`ErrorNotPublic`), so it first asks `genericBoundReachesMember`: the call sits in
an instance (`instnode` names the call that made it) whose generic, function or
type, bounds a parameter by a trait, the parameter's argument is this type, the
type declares that trait, and the trait requires a member by this name. Only a
member the trait names is reached: another private member of the same type, or one
of a second trait the generic does not bound by, stays refused, and so does a call
written anywhere that is not such an instance's body. The field read is not a
separate path; `x.id` goes through the same lookup. A clause under a `||` reaches
nothing (the body may rely only on what every alternative gives). Pinned by
`trait_priv_is_generic` (runs) and `trait_typecheck_priv_is_generic` (refusals).

⚠ **A slot is filled by no stronger a `self` than the trait's method declares.**
`fnSigVrefEqual` skips the receiver, so a vtable slot's match would satisfy a trait's
`self: &` with a method taking `self: &mut`, and a call through a `&<Trait` would
change what it was lent to read. `structMapVtableImpl` asks `fnSigVrefSelfFits`:
the trait's borrow permission must `permMatches` the implementer's (a `self: &mut`
method satisfies `&`, `&uni` satisfies `&mut`, `&imm` satisfies nothing but `&imm`), and a
`self` that is not a borrow is not compared. A closure's method is held to it
too: it takes the `self` its body needs, so a literal that changes state is
refused where the trait says `self: &`, under every holder
([closure](closure.md)). `fnSigCallRefusal` says why a coercion was refused
(`fnSigVrefSelfRefusal`, `ErrorVtableSelf`), at an argument, an initializer and
an owner's making; other positions report the generic type mismatch.
`trait_typecheck_vref_self` pins the refusals and `trait_vref_self` what runs.

⚠ **A method satisfies a requirement as a subtype of its signature, by a recast alone.**
`iNsTypeFindVrefMethod` is every route's one question (a bound and a reference's
structural fit in `structMatches`, `is` in `structCheckTraitReqs`, a slot in
`structMapVtableImpl`, an enrichment's, a callable's `()`). It takes the candidate
of exactly the requirement's signature (`fnSigVrefEqual`) when the name has one,
and else the sole candidate that satisfies it as a function reference's signature
satisfies another (`fnSigVrefMeets`): each parameter after `self` a supertype of the
requirement's (contravariant), the result a subtype (covariant), by the same
`itypeMatches` in `Regref` that `fnSigMatches` asks. Only `EqMatch` and
`CastSubtype` count: a wider number or a value made an `Option` is a conversion
(`ConvSubtype`), and a vtable slot is called with the
requirement's values, so none could be built without a thunk. A value held by
value counts only for an enrichment and its base (`structExtendsEquiv`): a variant
passed or returned for its enum is a different aggregate and is read as another
value, so only a reference to either recasts. That one test is
`fnSigRecastSameLayout`, and every route asks it (`fnSigMeetKind`, below;
`ErrorFnRefByValue`). A requirement naming `Self` (through
references or a pointer) keeps its exact reading, and lifetimes are
`lifeSigMeets`' as before. `trait_method_variance` pins what is accepted and
`trait_typecheck_method_variance` what is refused.

**`Self` by value in an open trait's requirement** (`b: Self`, a by-value `self`,
a result `Self`): `varDclSizeCheck` (`stmt/vardcl.c`) does not report it as a
trait held by value (`ErrorNoSize`, 1069), because `Self` there stands for the
type satisfying the trait, which has a size; a default using it is cloned into each
implementer. A closed trait (`HasTagField`, `SameSize`) and an enum keep their
own reading. A virtual reference to such a trait is still refused where a struct
is given as one (`trait_typecheck_self_by_value`; `trait_self_by_value` runs the
rest). When the struct satisfies the requirement as a bound would but not as a vtable
slot does, the refusal is `ErrorInvType` with `fnSigConvSelfByValueRefusal`'s words
(`types/fnsig.c`, reached from `fnSigConvRefusal`, so from every site that
coerces): the requirement, and the parameter or result that holds `Self` by value.
A requirement using `&Self` keeps the plain mismatch.

**One rule, spelled once** (`fnSigMeetKind` in `types/fnsig.c`; `fnSigVrefMeets`,
`fnSigMeets` and `fnSigMeetsMethod` are its three forms by what stands first in the
two signatures: a receiver in both, none, or in the implementation alone). Every
place a callable satisfies a signature asks it, with the calling convention compared as
`fnSigEqual` does for those that have no receiver, and `lifeSigMeets` for the
lifetimes (a result may hold fewer borrows than the signature allows): **a function
reference** (`fnSigMatches`, through `itypeMatches`), **a reference to a plain
function made a callable** (`refvirtMatchesRef`, `&<fn(sig)`), whose stub
(`genlFnStubVtable`) calls the function with the callable's own values, **a module
satisfying a module trait's function** (`modTraitFindFn`, the exact candidate first and
else the sole one that satisfies it; module.md, "Module traits"), **an owner made of a
plain function reference** (`Uni[fn(sig)]`, `typeLitNewCallable`), whose holder
(`closureFnHolder`) is an ordinary checked body that calls the function with the
callable's own values, and **a generic's `fn(sig)` condition** (`genericSigMeets`: a
function type by `fnSigMeets`, a struct's pub `()` by `fnSigMeetsMethod`, which
skips the receiver and, counting lifetimes by position, asks none). None needs a
thunk, for the same reason: only a recast of one layout is accepted, so the values
the callable is called with are the function's (a generic's instance is checked at
its argument). Each reports a by-value variant/enum difference under
`ErrorFnRefByValue` from the same cause (`fnSigLayoutDiff`, `fnSigLayoutSpell`), in
its own words. `closure_fnref_variance`, `closure_callable_owner_variance`,
`generic_fn_bound_variance`, `ref_fnref_lifetimes`, `module_trait_variance` and
their `typecheck` scenarios pin them.
| `namespace` | every named member: fields, methods, macros, overload sets, `Self`, **an enum's variants** — each a `StructNode`, bound at parse, and never a member of the enum's values: a lookup through a value passes one over (`fnCallLowerMethod`) — and what a fold admits — a **copy** of a folded field (a `FieldDclNode` with a `hop`) and an **alias** (`AliasDclNode`) for a folded method, overload set or macro method, for every member of an `extends` base but its fields, `final` and `clone` (those two are copied into `nodelist`, as a trait's defaults are), and for every member a sibling `use` admits. The copies and aliases live here only; `fields` and `nodelist` never hold one |
| `dropfn` | NULL until type check settles the layout, and set as part of it, before any method is checked — an enum's once its variants are laid out, and only where one of them has something to do as it dies (type check, step 8a) |
| `dclinfo` | owner and the facts its symbols are spelled from — [Names and Namespaces](../../../../doc/design/names-and-namespaces.md), "Symbols". The owner is a module, or the enum for a variant declared inside one — for an extension's copy of a base variant, the extension, so the copy's methods are spelled after it. Read for one thing besides naming: rejecting a variant declared outside its enum's module, through `dclInfoGetModule` |
| `basetrait` | the **type expression** of the first abstraction an `is` names, or of the enum a variant belongs to — a `NameUseNode`, or an `FnCallNode` for a generic base. **Not a `StructNode*`.** Two helpers unwrap it and they answer different questions: `structBaseTraitDcl` takes **one hop**, to the declaration this type stands on, while `structGetBaseTrait` recurses to the **bottom-most** one. Picking the wrong one is how the infection loop hangs |
| `extendsbase` | the **type expression** whatever base an `extends` names, on the same terms: the concrete type this enriches, or, **on an enum, the enum whose variants join this one's set**. **A separate slot from `basetrait` on purpose**: they are different assertions, a type may write both, and every walk that reads `basetrait` is asking about an abstraction — which is also why an enum's base is here and not there, since no substitution runs between the two enums. `structEnumBaseDcl` unwraps this one for an enum. A generic enum is named here with its arguments (`Option[T]`), an `FnCallNode` until type check replaces it with the instance |
| `extendsdcl` | an **enriched** base's declaration, written once its members have been taken and NULL until then — so it says both *which* type this enriches and *that* the enrichment has happened, which is what tells name resolution's expansion from type check's. `structExtendsRoot` walks it to the bottom of the chain, and `structExtendsEquiv` compares two roots: that comparison is the whole substitution rule. **Always NULL for an enum**, deliberately: an enum extension licenses no substitution, so it writes nothing the rule reads |
| `siblings` | a **field-like node per type-body `use`**, or NULL: its `vtype` the type expression of the sibling named, its `fold` what the clause admits. Never in `fields`, because a sibling contributes no representation; the node type is reused for what it already carries through cloning — a type expression and a clause. Read only by `structUseSiblings` |
| `condis` | a generic type's **`is` entries carrying a condition**, `is Move if T is Move`, or NULL: a placeholder field per entry, its `vtype` the trait named and its `value` the condition. Never in `fields` or `basetrait`, and never taken into the template: each instance meeting the condition gets a placeholder of its own, and lacks the entry otherwise ([generic](generic.md), "Name resolution" and "Type check"). Always NULL on an instance |
| `lifecycle` | unlowered copies of this type's `final` and `clone`, set aside as its layout settles and before its methods are type checked (`structKeepLifecycle`), or NULL. Read only by an enrichment taken after that — in type check, where this type or its enrichment is a generic's instance — since by then the methods themselves may be lowered (see Hazards) |
| `derived` | for an **enum**, its variants in declaration order — **an extension's begins with its copies of its base's list**, in the base's order, and they are in no module's node list, so this is how the module walk and generation reach them (`structEnumCopyCount` says how many: those whose `instnode` is the extension). A generic instance's list holds the instances of its template's variants, copies included, put there by `genericMemoize`. A variant is in exactly one enum's list. The index is the `tagnbr` only where nothing pinned one, which is what generation asks before using the tag to index the vtable list |
| `traits` | every abstraction whose members were taken — the base, and each further name in the `is` list (every name, for an enum or a variant) — or NULL. Written where the members are taken (`structInheritTrait`), and for an instance's `is` entry whose condition it meets as the instance is cloned (`cloneStructNode`; a copy into a generic module's instance lists the instance's copy of a trait the module declares), and read by type check's two requirement checks and by a library compile's export of the methods meeting a requirement (`fnIsTraitMethod`), the only things that still need to know which trait a requirement came from. **Which entry is the base is asked of `basetrait`, not of this list's order**, since the field walk that fills it runs backwards |
| `fields` | all fields in layout order. A declared field may carry a fold clause (`FieldDclNode.fold`); a folded copy is never here |
| `vtable` | NULL until `structMakeVtable` |
| `callsig`, `callmut` | on the trait the compiler writes for a signature behind a virtual reference or an owner (`&<fn(sig)`, `Uni[fn(sig)]`; `fnSigCallTrait`): the signature, and whether its one `()` takes `self: &mut` (else `self: &`). NULL and 0 on every other type. `structMapVtableImpl` holds an implementer's `()` to that `self` (`fnSigCallSelfFits`) ([closure](closure.md)) |
| `latewhere` | on an instance of a generic type made while an argument was still being laid out: its members whose `where` waited on that layout, not yet decided. Cleared when they are, by the queued `genericLateWhere` or by the first read of the instance's members (`genericLateWhereNow`); NULL on every other type ([generic](generic.md)) |
| `tagnbr` | discriminant value, assigned at parse: the value the author pinned, which may be negative, or the next in sequence (`structTagFollow`). **All 64 bits, read as `tagstate` says** |
| `tagstate` | `TagUnassigned` between reading a variant's name and settling its value, so keeping a pinned value and assigning the next in sequence are one test; after that, **whether `tagnbr` is below zero** (`TagNegative`) or reads unsigned (`TagNonNeg`). A value may be anything `u64` or `i64` holds, and 64 bits hold either but not both — `0xFFFFFFFFFFFFFFFF` and `-1` are the same bits — so the duplicate check (`structTagSame`) and the fit check against a declared type (`enumTagFits`) each read the number the author meant. **A variant of an extension stays unassigned until name resolution**, which is when the base's values are known and its own can continue from them |
| `llvmtype` | generation memoizes here; non-NULL means "already generated" |
| `lifeparms` | the lifetimes it declares in its brackets, apart from its type parameters (`LifeParms`, `ir/types/lifetime.h`), or the one its fields name where its brackets declare none; NULL for a struct naming none. Settled at the end of its parse (`lifeStructDeclare`), which also gives an enum's variants their enum's. **Shared, never cloned**: a lifetime is never instanced, so every instance of a generic struct reads the template's. A field's slots are its own (`FieldDclNode.lifeslots`, `lifeFieldSlots`), each instance's field asked afresh |
| `carriesborrow` | `itypeCarriesBorrow`'s answer to whether a value of the type may hold a borrowed reference: `CarriesBorrowUnknown` until asked, `CarriesBorrowAsking` while its own fields and variants are being asked (a cycle through an owning reference or pointer that reaches it again adds nothing), then `CarriesBorrowYes` or `CarriesBorrowNo`. It is remembered only once the struct is type checked, and a "no" that leaned on a struct still being asked is not remembered. `newStructNode` sets it unknown, and so does `cloneStructNode`: an instance's fields are its own question |
| `mustuse` | declared `@mustUse` (`parseStruct`): a statement that drops a value of the type is warned (`discardCheck`). An enum's covers its variants. Copied into an instance with the rest of the node |
| `carriesending` | `itypeCarriesEndingBorrow`'s answer, kept the same way: whether a value of the type may hold a borrow of a lifetime that ends, a `'static` borrow passed as a key is. What a signature says a value may carry asks this (`lifeGather`, `lifeHeld`) |
| `carrieswritable` | whether a value of the type may hold a writable (`&mut`, not virtual) borrowed reference, kept the same way. `itypeWritableBorrowDepth` answers 0 at once for a struct that cannot, however deep its fields nest |

**What tells the three apart:**

| | `TraitType` | `EnumType` | `SameSize` | `HasTagField` |
| --- | --- | --- | --- | --- |
| `struct` | — | — | — | — |
| `trait` | yes | — | — | — |
| `enum` | yes | yes | yes, unless `@unsized` | yes, once it has variants |
| a *variant* | — | — | inherited | inherited |

**A trait carries neither closed flag, and refuses to.** A `struct` written inside
a trait's body is `ErrorOpenTrait`: an open set of implementers cannot be numbered,
so there is no discriminant to give them, and a closed set is what `enum` is.

**`EnumType` is the enum's, never a variant's.** It says what the author wrote, so
a diagnostic can name the construct and a body can be told what it may declare.
The two closed flags travel down to the variants because they are facts about
layout; this one does not, because it is a fact about the declaration.

A variant is a plain struct with a `basetrait`, a `tagnbr`, and no `derived`.
**A `struct X is Trait` is in no `derived` list** — `derived` means "an enum's
variants", never "a trait's implementers".

The infectious flags — `MoveType`, `OpaqueType`, `ZeroSizeType` — are computed
from the fields during type check. Whether a value may cross threads is not one
of them: it follows owning references to types that may not be laid out yet, so
it is asked of the whole type when something crosses (`itypeThreadBound`,
remembered in `threadbound` as `carriesborrow` is). A field's move-ness is asked of
`itypeIsMove`, not read off its type's flags, because a tuple-typed field carries
no flag and moves when one of its elements does. `NullablePtr` is set only during
generation.

⚠ **`OpaqueType` means "no value of this may be held", and three unrelated facts
set it**: the type was declared `@opaque`, it is a trait or an `@unsized` enum, or
one of its fields is unsized. **Only the first means there is no layout.** A
trait's own fields are known and indexed, and a struct with an unsized field is
refused by type check (`ErrorNoSize`, `struct_typecheck_nosize`) long before
anything asks for its layout. `DeclaredOpaque` marks the first case at parse, and
it is what generation asks; reading `OpaqueType` there left every trait an opaque
LLVM struct, which is why a reference to a trait could not be lowered.

## Parse

`parseStruct` arrives with much already done:

- `@opaque` and `@unsized` attributes consumed into flags. `@unsized`
  *clears* `SameSize`, which the caller set: padding is the default and the
  attribute declines it. On anything but an enum it is `ErrorBadUnsized`, since
  nothing else has variants to pad.
- **The `trait` modifier is read before the attributes**, so it sits against the
  kind keyword it qualifies. `struct trait` sets `TraitType`, which is the flag
  the bare `trait` arm in `parseGlobalStmts` sets already. Written twice it is
  `ErrorDupTrait`, since the one spelling says everything the two would.
- `enum trait` is `ErrorEnumAbstract`, and so is `struct trait` on a **variant**.
  **The absence is deliberate**: an enum's identity is its variant set, so
  anything a caller could hold behind an abstraction of one either is that set,
  and so is the enum, or is open, and so is a trait — and a variant is one
  concrete member of such a set, which has no abstraction for the same reason.
  `enum_parse_decl` pins both, so nobody adds an abstract enum for symmetry with
  the kinds that do take the modifier.
- An enum may name the **integer type its tag values are laid out in**, read with
  `parseTypeName` and attached to the discriminant's own type node. It is the
  type's, not the field's, which is why it is carried on `EnumNode` rather than
  settled here.
- An **unnamed type is still built**, under `anonName`, so the body is still
  parsed rather than dumped onto the module's statement stream.
- Each method joins the type through `iNsTypeAddFn`, which records the type as
  its owner; that is what spells its symbol `Type_meth` at generation.
- **A trait's `type Cursor: Iterator[T];` is an associated type**, a type
  parameter of the trait that no use writes (`parseAssocType`, `FlagAssocType`),
  so a trait declaring one is generic even with no brackets. A struct's or a
  variant's body may declare `alias Cursor = Up;`, a type alias in its namespace
  and member list, which is how a type says one outright; otherwise the method
  that mentions it says it ([generic](generic.md), "Associated types"). An entry
  of an `is` list naming such a trait is completed with what the type says at
  type check (`genericAssocCompleteIs`), before the instance is made.
- **`is` takes a comma-separated list.** On a struct or a trait the first name
  becomes `basetrait`; each further one becomes a `FieldDclNode` named `_` flagged
  `IsMixin`, a **placeholder standing for a trait, which name resolution removes
  once it has taken the trait's default methods** — or type check does, when the
  trait is an instance of a generic. Only the first may require fields, and the
  rest are therefore field-less, which is why a placeholder for one costs no
  layout. A placeholder is replaced by fields rather than removed only for an
  enum, and only the base placeholders name resolution inserts — a variant's enum,
  an extension's base — ever stand for one: **they carry the base's name, and a
  placeholder read from a list is anonymous**, which is how `structRefuseClosedIs`
  tells the two apart.
- **On an enum or a variant, every name in the list is a placeholder**, the first
  included. An enum stands on nothing — a NULL `basetrait` is what marks an enum
  as the base of its own variants throughout — and a variant's `basetrait` is its
  enum, supplied by `parseAddVariant`. So what either names is an open trait taken
  in beside that relationship, never a base; the node list it builds is the one
  the retired `mixin` built, and the IR is the same. **A variant naming its own
  enum** by its bare name is `ErrorVariantDcl` here (`parseNamesType`); spelled
  some other way it is caught at name resolution in the same words. **An enum that
  extends another may not write `is`** (`ErrorEnumExtends`): its copies of the
  base's variants were written against the base with no body to satisfy a new
  requirement in, and the base's own `is` comes along with them — measured, a
  reference to the extension converts to the base's trait. A struct may write both
  clauses because it owns what its `extends` copies in; an extension does not own
  the variants it copies.
- **`mixin` is retired into `is`** [Jon 25 Sep], and kept a keyword only so that
  `ErrorMixin` can point at `is`: released to an identifier, `mixin Meter;` would
  read as a field named `mixin`. The statement is read through, fold clause and
  all, and nothing is built for it. The `IsMixin` flag keeps its name as the
  machinery an `is` list builds through.
- **`is` and `extends` are read in a loop, each once, in either order**, because
  they are different assertions: `is` names the abstractions this type complies
  with, `extends` names the one concrete type it enriches. A repeat of either is
  `ErrorExtends`, as is `extends` on a **trait** — an abstraction holds no value,
  so there is nothing of it to enrich. On an **enum** the keyword means the third
  relationship, the enum whose variants join this one's set, and it is read into
  `extendsbase` like any other base. A **variant** writing it is `ErrorVariantDcl`:
  its fields are its enum's, so it has no representation of its own to stand on.
- **An enum that extends another declares, beside its variants, only what can be
  given to its copies of its base's variants**: a method with a body, a static
  function and a static (`parseIsEnumExtension`). The rest is `ErrorEnumExtends`
  where it is written, each with its reason: a **requirement** (a method with no
  body), because the copies were written against the base and have no body to satisfy
  it in; a **common field**, because it would move what the copies' methods read;
  a **discriminant** field, or an integer type for its tag, because its layout is
  its base's, shared with the variants it takes from it, so no discriminant is
  synthesized here either; a **macro**, which reaches no copy
  (`parseEnumExtensionMember`); and an **`is`** on its declaration line, above. A body with no variant at all is the same code,
  reported at the declaration's own name — the block has ended by then, so the
  lexer is on whatever follows it.
- A field's trailing `use` clause (`parseFoldClause`) is stored on the field,
  with an alias per listed name positioned at the item; **nothing enters the
  namespace at parse**, since whether a name is a field or a method is not
  known until the field's type is. `use` on anything that is not a struct's
  field, a struct's body or **a module's global** — a local, a parameter, a
  static, an `is` clause, a trait's or an enum's field or body — is
  `ErrorBadFold` there, so the diagnostic is the fold's own. **A module's global
  does fold**, because a module is the namespace a name would fold into and a
  global is its one-instance analogue of a field
  ([Names and Namespaces](../../../../doc/design/names-and-namespaces.md), "Folding through a
  global"); `parseVarDcl` admits the clause only where `ParseMayFold` says so,
  which is the module-level declaration alone, `extern` or not [Jon 25 Sep: the
  fold reads only the declared type, which an `extern` global has]. **`is` names abstractions and
  folds nothing**: an abstraction has no value for a folded name to be reached
  through, and delegation is what a field's own clause is for.
- **`pub use` is refused at every type-level site**, and so is the retired
  `use pub`, `ErrorBadPub`: a folded
  member of a field's type is as visible as the field it is reached through, and
  a sibling fold declares no name of its own. Only a module's global has a
  visibility of its own to declare.
- **A long list may be written as a block**, `use { a, b as c }`, at any site. The
  braces hold the list and nothing else, so a block is never a star clause and
  `but` has no place in one.
- **A `use` standing as a statement in a struct's body folds a SIBLING in**
  (`parseUseSibling`): the type it names, then what it admits of it. Held in a
  field-like node on `siblings`, as a further name of an `is` list is held in one, so
  that one node type carries a type expression and a fold clause through cloning —
  and off the field list, because a sibling contributes no representation. It
  declares no name of its own, so `pub` before it is `ErrorBadPub`; each folded
  name carries its target's visibility instead. **Naming the sibling is what asks
  for its whole member set**, so a bare clause is a star clause and `*` written
  out is `ErrorBadFold`: one spelling, and `but` still narrows it.
- **A variant has two spellings and they build the same node.** A `struct` written
  inside an enum is one; so is a **bare name**, which declares an empty struct
  variant and is what lets one construct serve a plain set of named symbols as
  well as a set carrying payloads. Both set `HasTagField` on the enum, take the
  enum's generic parameters, get a synthesized `basetrait`, and are put on the
  module's node list, so the module's walks resolve, check and generate them. **A
  variant's NAME is bound in the enum's namespace**, not the module's: it is
  reached as `Colors.Red`, two enums may each have a `Quit`, and it is bare in a
  module only where a module's `use` of the enum folds it in
  ([module](module.md)). It is owned by the enum, so its symbols are spelled after
  it.
  - **A variant shares the enum's one namespace with its fields and methods**, so
    a variant of the same spelling as either is `ErrorDupName`, reported on
    whichever is written second.
  - **What tells a bare-name variant from a common field is the token after the
    name**: `,`, `;` or `=` makes it a variant, and anything else is a type, so it
    is a field. The field node is therefore built while the lexer is still on the
    name, before the choice is made, so that a diagnostic about either points at
    the name rather than at what follows it.
  - **A variant restating what the enum decides is `ErrorVariantDcl`** — its own
    enum named in its `is`, or its own generic parameters. One code for both,
    because a reader would not branch on which and the remedy is the same: delete
    it. Other traits in its `is` are its own to name.
- **Tag numbering runs across the whole body**, ascending from zero, and a written
  value resets it, so numbering continues from there — **except in an extension,
  whose numbering waits for name resolution**, since the values its base's variants
  hold are not known until the base is. Two variants holding one
  value is `ErrorDupTag`, reported on the second. **A variant may name open
  traits beyond its enum [Jon 25 Sep], but never a second base** — ⚠ *the second
  half is Penny's default, not his ruling* [Penny 22 Sep], standing unless he
  objects — a variant's relationship to its enum is membership, the enum owns its layout, and a base
  would require fields the enum did not put there. So the traits it names are
  taken in as placeholders, and one that requires fields is `ErrorIsaMulti`
  (`structCheckIsaFields`), as it is on an enum's own `is`.
- **A tag field is synthesized at position 0 of an enum** that has variants and did
  not place its own, and every variant inherits it through its base placeholder. A
  trait's implementers are open-ended, so no value could be
  unique and there is nothing to synthesize; `%Box = { i32 }` for a struct whose
  own declaration is one `i32`, whatever it is-a, and naming several abstractions
  costs nothing, because there is no discriminant for a second one to duplicate.
  **The
  discriminant is marked `IsTagField` here** — the synthesized field, or the enum's
  first `tag`-typed field where one is written — because a variant copies the enum's
  fields as soon as it is name resolved, before the enum is type checked; type check
  validates the mark and refuses a second one.
  **Tag only** (`structEnumIsTagOnly`) means an enum whose own fields are just that discriminant and
  its `is` entries (`IsMixin`) and whose variants hold nothing: such an enum compares with
  `TagEqIntrinsic`/`TagNeIntrinsic` and gets no `-eq` function, so declaring a trait does not
  change how it compares.
- **`tag` is recognized only where a field's type is written**, so it is not a
  reserved word and `pub tag: i32` still declares a field named `tag`. Written on
  anything but an enum it is refused here, which is what keeps the type-check rule
  below to one question: does this enum carry more than one.
- **An enum with no variants is `ErrorNoVariants`.** Its identity is its variant
  set, so an empty one names nothing a value of it could be. An extension with none
  is `ErrorEnumExtends` instead: it would hold its base's, so what it lacks is not a
  value but a reason to exist.

## Name resolution

`structNameRes`, in a strict order that matters. **The dictionary is built
whole before any method body is resolved**, so that a body may name an
inherited member bare, exactly as it names the type's own.

1. Return at once if the type is already resolved or under way — it may have
   been reached by demand before the module's walk got to it — and mark it
   `NameResolving`.
1a. **An enum gets its `==`, and its `!=` where every variant is empty**
   (`structEnumAddEquality`). Entered in the
   namespace and *not* in `nodelist`, because this is the enum's own comparison and
   not a requirement on its variants: a vtable slot, a conformance requirement and a
   default cloned into every variant are all read off `nodelist`. Added here rather
   than at type check because name resolution finishes for every module before type
   check begins, so nothing can look the name up too early. **An extension's waits
   for step 4c**, because which comparison it gets depends on whether any variant in
   the whole set — its base's included — carries fields.
2. Push the hook table. **A variant pushes one more first, beneath it, and hooks its
   enum's namespace there** (`structEnclosingEnum`, from the variant's owner;
   `structHookEnclosingEnum`), all of it but — for an enum that is not generic — the
   methods a value answers, which the variant has as its own clones, hooked nearer.
   A generic enum's clones join only once an instance is type checked, so its
   methods and method overload names are hooked from the enum: the use binds to the
   enum's, the instance's clone maps it to the enum instance's (`genericMemoize`),
   and type check lowers a bare method call to `self.name`, found by name in the
   variant, whose own clone it is. The reason for all of it:
   anything written inside an enum's braces sees every name the enum declares bare,
   and a variant's body is written there, but a variant is a module node resolved on
   its own, so the enum's hooking at step 7 never reaches it. Beneath, so every name
   the variant hooks itself — `Self`, its generic parameters, its fields and
   methods, what it inherits — wins a clash with one of the enum's. The enum is
   demanded before it is hooked, because an extension's namespace holds its copies
   only once it is resolved (step 4c). **An extension's bases' names are hooked in
   the same frame** (`structEnumHookBaseNames`, as at step 9a), so a variant the
   extension adds sees them bare too. Both frames are popped at the end. An
   extension's copy of a base's variant never reaches here: it is cloned resolved,
   so its bodies keep what they bound in the base's scope.
3. Resolve generic parameters **inside** the push — resolving one hooks it, so
   doing it beforehand would bind it in the enclosing scope and the matching pop
   would never remove it. All are hooked before any bound is resolved
   (`genericParmsNameRes`).
4. **Resolve `basetrait` now**, before the type's own namespace is hooked — the
   comment says "before any other name in type is hooked", and the reason is
   scoping: once step 7 hooks the members, they shadow module scope, and the
   type's own name is among them. When it names a declaration this type may stand
   on (a trait, and closed only if this type is), **insert a placeholder for it at
   position 0**, named for the base, exactly as a further name of an `is` list is
   held — which is how the base and the rest of the list become one mechanism.
4a. **Resolve an `extends` base and demand it too**, for the same reason, and
   check here that it may be enriched at all (`structExtendsEligible`). Taking
   its members waits for step 8a, after the field walk, so that whatever is left
   in the field list by then is a field this type declared — which is what
   `extends` forbids.
4c. **An enum's `extends` is taken here, whole** (`structEnumWrittenBase`,
   `structEnumOwnNamesFresh`, `structEnumSeedVariants`): the base is resolved and
   demanded as at 4a, a method or static this enum declares under a name the base
   has, anywhere down its chain, is `ErrorExtendsOverride`, each of its
   variants is demanded and **copied** (`structEnumCopyVariant`) to the front of this
   enum's `derived` list and bound in its namespace, this enum's own are numbered from
   the base's last value, its `==` is made, and the base stands as a **placeholder
   at position 0** so the field walk splices its fields in exactly as a
   variant's enum does — or, for a generic base named with its arguments, leaves it
   standing for type check, as a generic variant's enum is left. Before step 7, so
   the copies are names of this enum when its namespace is hooked. A clause that is
   refused is cleared, so nothing downstream asks about it again.
4b. **Resolve each sibling a body `use` names**, for the same reason again. It is
   demanded at step 5 with everything else, which is what makes its own `extends`
   taken before the base it shares is compared with this type's.
5. **Demand each trait a placeholder names, the type of each field that
   carries a fold clause, and each sibling** (`structNameResDemand`): resolve it now, in its own
   module's scope if it lives elsewhere, so that its own members are complete
   before they are read. Still before this type's names are hooked, so the
   trait's bodies bind in the trait's scope and not in this type's. A trait
   already under way is a cycle — `A is B is A`, or a trait naming itself in
   its own `is` list — and is `ErrorCircular` where it is named; the compiler used to
   loop here without end. A fold from a type still under way is refused at
   step 9 instead. **Before it is demanded, a placeholder read from an `is` list
   that names an enum is refused and dropped** (`structRefuseClosedIs`): every
   name of every list is checked, not only the first, which is judged at type
   check as the base. It is `ErrorInvType` in the base's words, or
   `ErrorVariantDcl` where a variant has named its own enum in a spelling the
   parser could not see through. Until 25 Sep 2026 only the first name was
   checked, and `is Named, Left` gave a plain struct Left's tag and fields.
6. Insert `Self` into the namespace, aliasing the struct to itself — done
   ahead of step 4, in fact, since a field's type may name it. This is what
   `parseFnSig`'s `Self` inference for a method parameter depends on.
7. Hook the whole namespace. An enum's holds its variants, so the enum's own
   method bodies name them bare with no `use`; a variant's bodies have the same
   names from the frame step 2 hooked beneath its own.
8. **Walk the fields backwards** — so that splicing does not move a field not
   yet reached — resolving each ordinary field and **expanding each placeholder
   whose base is resolved** (`structInheritTrait`, under a clone state whose
   `Self` is this type). What the base contributes decides what happens to the
   placeholder: **a trait contributes no fields, so it is simply removed**, while
   **an enum's fields replace it** as clones in the enum's order, entered in the
   namespace (a name the variant already declared is `ErrorDupName`, reported on
   the clone, which keeps the enum's position). Either way, a copy of each
   default method whose name the type does not declare. The copy has its signature
   and `where`; its body is cloned, checked and generated when something refers to
   it (`fnBodyCopyDefault`; [generic](generic.md), "Method bodies on demand", says
   which copies do not wait). **An enum's `final` is
   no default a variant overrides**: it runs for every value of the enum, after
   the variant's own [Jon 26 Sep]. A variant declaring no `final` takes it as
   its own; one declaring its own keeps a clone of the enum's beside it
   (`structAddEnumFinal`), in `nodelist` under `enumFinalName`, `-final`, which
   no source spells — so it is checked and generated as the variant's method,
   its symbol spelled after the variant, but no name reaches it and it answers no
   requirement — and the variant's drop calls the two in turn (step 8 of the
   type check). An extension's own `final` is kept beside a copy's the same way
   (`structEnumCloneOwnMethods`). A
   requirement with no body is inherited as it is, so that the name is in the
   dictionary: a trait passes it on, and a struct is told to implement it by
   type check. The new entries are hooked as they land. A placeholder whose
   trait is an instance of a generic is left for type check, since the instance
   does not exist yet.
8a. **Take the concrete base's members** (`structEnrichFromBase`, under
   "Enrichment" below): its fields copied in at the front, its `final` and
   `clone` cloned into this type's methods with `Self` retyped, every other member
   of it entered as an alias. Here rather than in the walk, because the walk is what
   removes the placeholders, and before the two steps below, so that the copies
   are indexed with everything else and a fold clause that came across on a copied
   field is expanded against the copy.
8b. **Expand each body `use`, in the order written** (`structUseSiblings`, under
   "Sibling folding" below). After the base, because the shared base is what
   licenses the fold and this type's own members must be in place for a collision
   to be reported at the clause that caused it. Then index the fields, so that a
   copy a fold makes next takes the index of the field it stands for.
9. **Expand each fold clause, in field order** (`structFoldExpand`, under
   "Name folding" below), after every trait's members are in place, so a folded
   name colliding with an inherited one is reported at the fold. A clause on a
   field whose type is not a declaration yet — an instance of a generic — waits
   for the instance's type check.
9a. **An enum that extends another hooks its bases' names** (`structEnumHookBaseNames`),
   down the whole chain, in the frame its own are hooked in, skipping every name it
   already holds and every name a nearer base holds: anything written inside an
   extension's braces sees its bases' names bare, exactly as it sees its own, and
   the nearer name wins. Last, because by now its namespace holds everything it
   will — the copies, the clones of a base's methods the walk spliced in — and a
   frame is unhooked in the order it was hooked, so one name hooked twice in it
   would be restored to the first hook rather than to what was there before. See
   "An enum extending an enum".
10. Resolve the methods declared here — only those; the clones arrived resolved
    in the trait's scope, and this walk cannot be repeated on a node. **An enum
    extending one that is not generic then clones its own bodied methods into its
    copies** (`structEnumCloneOwnMethods`), which arrived resolved at step 4c with
    their enum's members already spliced; see "An enum extending an enum".
    **A type declaring `is Move` is then marked `MoveType`**, every
    abstraction being taken in by now, so a type asking before this one is
    laid out is answered — a region ref's references among them ([What a
    region is](module.md)). See "Move and Copy" below.
11. Pop, and mark `NameResolved`.

**Reached by demand.** `structNameResDemand` is the one place name resolution
leaves walk order, and it is confined to a type declaration reached from
another type declaration, so what is hooked at the jump is known: module names,
and the demanding type's generic parameters. A type in another module resolves
with that module's namespace hooked in place of the current one (`modHook`), so
nothing of the demanding module is in reach, and that namespace
already holds everything the module folded in, because every module's folds run
before any module's body is resolved. What the demand asks for first is
`modFoldNames` on that module, which is a no-op except where the fold pass itself
is what reached the type — a global's fold in one module demanding a struct of
another. See [module](module.md).

## Type check

`structTypeCheck` is the longest ordered sequence in the compiler. **It is the
type's layout and nothing else**: its members — steps 9 and 10 — are checked by
`structCheckMembers` once no layout is in flight anywhere, so no member ever
meets a type half laid out. [Type Check](../phases/type-check.md), "Layout before
members", is the mechanism.

1. **A template returns immediately** — only clones are checked.
1a. **An `extends` base name resolution could not take is taken here** — this
   type is an instance of a generic, or the base is, so one of them was not a
   declaration until now. Eligibility is checked exactly as name resolution checks
   it; the members are taken at step 4a. Nothing is hooked, because no body is
   resolved after this, so such a member is reached as `self.name` inside this
   type's own methods (see Hazards). **An enum this one extends is type checked
   here** and nothing else: name resolution took its variants and members already,
   and what is wanted from it now is its discriminant's width, settled at step 5a on
   the node the two of them share. A generic base was written with its arguments,
   so `extendsbase` is an instantiation, type checked here into the instance it
   names; the placeholder standing for it is expanded at step 4, as a generic
   variant's enum is.
2. Type check `basetrait`; require an abstraction — `ErrorInvType`, since a
   subtype relationship runs from a concrete type to an abstraction and never
   between two concrete types; require the closed-ness to match —
   which is what refuses a type outside an enum joining its variant set;
   propagate `SameSize`/`HasTagField` down from the bottom-most base, and
   require a closed type's derived types to share its module. A base
   name resolution did not expand — it is in `traits` when it did — is an
   instance of a generic that exists only now, so **insert a placeholder
   for it at index 0** as name resolution would have. Where `traits` holds the
   *template* of the generic `basetrait` names, it was taken in before the copy
   was made (a generic enum's copy of a variant of an enum that is not generic), and
   the entry becomes the instance.
3. Type check every trait in `traits`, so each is laid out before this type is.
4. **Walk fields backwards.** Backwards so that splicing does not invalidate the
   cursor. An ordinary field is type checked. A placeholder still standing —
   the generic case, an instance of a generic trait or an `is` entry whose
   condition the instance's arguments satisfy (`condis`) — is expanded exactly as name
   resolution expands one (`structInheritTrait`), except that nothing is
   hooked: no body is resolved after this. Such a type's inherited members
   cannot be named bare (see Hazards). One read from an `is` list that names an
   instance of a generic enum is refused and dropped here, as name resolution
   refuses a declaration (`structRefuseClosedIs`).
4a. **Take the concrete base's members** where step 1a found one to take, as name
   resolution takes them at its own step 8a and in the same place in the order.
   **Then any body `use` name resolution could not expand** — this type or the
   sibling was an instance of a generic, so one of them was not a declaration until
   now. Nothing is hooked, so such a member is reached as `self.name` inside this
   type's own methods (see Hazards). Then expand any fold clause name
   resolution left — a field whose type was an instance of a generic — and
   **refresh every folded copy** (`structFoldRefresh`): a copy took its
   origin's type node and index when the fold was expanded, and type check may
   have replaced that node (an instantiation becomes its instance) and
   re-indexed the fields, so each copy takes its origin's type, permission and
   index over again, the origin demanded first.
5. **Walk forwards**: assign `FieldDclNode.index` over the final order, OR the
   field types' infectious flags together, and validate the tag field: the one
   marked at parse is the discriminant, and a second `tag`-typed field is refused.
   **Asked only of the enum**, never of a variant, whose fields are clones of its
   enum's — asking again would report the enum's mistake once more per variant, at
   the same position and in the same words, which no scenario could tell apart.
5a. **Settle the discriminant's width** (`structSetTagWidth`). It follows the
   tag **values**, not the variant count, since a pinned value is what lines
   an enum up with another language's constants and `Red = 0xFF0000` needs four
   bytes however few variants there are. A negative value makes the discriminant
   signed (`EnumNode.issigned`), as narrow as holds every value; only a negative
   value beside one past `i64`'s largest has no integer that holds both, which is
   `ErrorTagWidth` at that value. So is counting on past `0xFFFFFFFFFFFFFFFF`,
   which would wrap to 0 and duplicate the first tag (`structTagFollow`, reported
   as the enum is parsed or its extension seeded). An enum that named its integer type has the
   width and the sign fixed there instead — that being the point of naming it — so
   a value it cannot hold is `ErrorTagWidth` rather than a silent widening away
   from the layout the author asked for. "Cannot hold" is the literal rule
   (`enumTagFits`): the value as written must fit the type, a negative sign
   counting, so `0xFFFFFFFC` does not fit `i32`, `200` does not fit `i8`, and a
   negative value fits no unsigned type. The message names the first value that
   does not fit and the type's range, worded as `ErrorLitRange`'s. The discriminant's type node is **shared, not
   cloned** (`clone.c`), so every variant's copy of the tag field reads the width
   set once here — **and so does every enum extending this one**, which is why an
   extension may not widen it: the node is the base's, and widening it would relay
   out the base's own values for the sake of a set the base knows nothing about. A
   value that does not fit is `ErrorTagWidth` at the extension, the same question a
   declared integer type asks, sign included: a negative value does not fit a base
   whose values are all zero or above. **An instance of a generic enum skips this step** —
   `genericMemoize` checks it through `structTypeCheckEnumInstance`, with its
   `derived` already listing every variant — and `genericMemoize` settles the width
   once the instance and its variants are checked: once per generic, since the
   template and every instance share the node and the tag values, and measuring
   each instance would report a declared type's overflow once per instance.
5b. **Verify the field requirements** (`structCheckIsaFields`), the layout having
   just settled, which is what an `is` asserts about. The base's own fields must
   be declared here, under the same names and types, in the base's order,
   beginning at position 0 — `ErrorIsaFields`, reported at the field that breaks
   the prefix, or at the type when the requirement runs off the end of its field
   list. And every abstraction past the first must require no fields, or exactly the
   first's (`ErrorIsaMulti`), since only one prefix can hold position zero. An enum base is exempt
   both ways: it splices its fields in, so a variant declares none of them.
   Then a type declaring `AtomicValue` is held to its shape
   (`structAtomicValueCheck`, "AtomicValue" below).
6. `final` forces `MoveType`, and so does a declared `is Move` or `AtomicValue`, which marked the
   type at name resolution and is counted again here so that it reaches as far as
   an inferred move does. `clone` does not clear it: no copy calls
   `clone`, so a copy is bitwise, and a copyable type holding a finalizer or an
   owner would be finalized once per copy. Then propagate up the base
   chain, one `structBaseTraitDcl` hop per iteration, stopping at a built-in
   trait (`corelibIsBuiltinTrait`): `Move`, `Copy`, `RegionRef`, `Traced` and the lending
   markers (below) describe the
   types declaring them and never take on their flags.
7. **`TypeChecked` is set here: laid out.** Fields are indexed, the type's own
   size is known, and the method set is complete. Just before it, a type that may
   be enriched sets its `final` and `clone` aside unlowered in `lifecycle`
   (`structKeepLifecycle`), for an enrichment taken after its methods may have
   been checked; so an enrichment reads `TypeChecked` on its base to know which
   to copy.
8. **`structSetDropFn`** — validate a `final` method, then, if any field has
   anything to do as it dies (`itypeNeedsFinal`: a value with a drop, a tuple or
   an array holding one, an owning reference whose release does something —
   into a region with `dealiasRef` or one that is `Move`, `regionReleaseActs`; a
   traced region's reference has nothing to do), synthesize a drop method, owned
   by the type so its symbol is spelled as any method's — ``Bundle.`-drop` ``,
   `_CNvNt6Bundleu11_drop_9b166b`, named `-drop` (`typeDropName`) because `drop`
   is an ordinary method name a type may declare itself, and the two would
   otherwise share a symbol — that is the value's whole death in the ruled order
   [Jon 26 Sep]: its `final`, then each field that needs finalizing, in field
   order, then each owning reference a field holds, released in field order. A
   variant that keeps its enum's `final` beside its own (name resolution, step
   8) always gets one, calling its own `final`, then the enum's, then the
   fields. With nothing but its own `final` to run, that `final` is the drop.
   The generated body holds only the `final` calls, built pre-lowered and
   **never type checked or flow analyzed**; generation runs them and then builds
   the fields' deaths from the layout (`structIsGeneratedDropFn`,
   `genlStructDrop`), since a field's death may be a tuple's or an array's, an
   owner's release, or reach through a nullable pointer, none of which Cone can
   spell. **Before the methods, and load-bearing**: each method's flow pass
   asks `itypeGetDropFnDcl` about its by-value `self` and its locals of this
   type, and a `dropfn` still NULL then finalizes neither. The fields are
   laid out by now, so every field's type's drop is settled, and
   `itypeNeedsFinal` asks a struct or an enum only for its drop. **A trait or an
   enum synthesizes none here**, and its `dropfn` is not its `final`: that
   `final` is cloned into each variant or implementer and never generated for
   the trait, so a drop call to it would reach no function. A method
   of a trait is its implementers' — cloned into them, required of them, never
   generated for the trait — so a synthesized `drop` method there was one more
   requirement, which no variant or implementer could satisfy (its own `drop`
   takes its own `self`), and a generic enum's instance cloned it into each
   variant, which the pre-lowered body cannot survive. An open trait holds no
   value and has no drop at all; an enum's is its own kind, settled at step 8a.
   An enum's common fields are spliced into each variant, so the variant's own
   `drop` finalizes them.
   A module is given its `drop` the same way, its globals standing for the
   fields ([module](module.md), "Init and final"). The generated `drop` carries
   `TypeChecked` from birth, so step 9's walk passes it by.
8a. **The type's members wait** in the members queue, and **an enum lays out
   its variants**: its size, and whether its values move or stay on their
   thread, are theirs, so its layout is not finished until theirs are. Each
   variant not yet begun — an extension's copies of its base's variants among
   them — is laid out now, unless one is in flight already. That means the enum
   was demanded from inside that variant's layout, and a sibling laid out there
   could hold that variant by value and find it unfinished, a cycle only by the
   order of the walk; so the enum waits in the variants queue instead, worked
   before any member once the layout in flight is done. The enum's members are
   queued ahead of the variants it lays out, in the order written.
   **The enum's drop is settled as the last of its variants is laid out**
   (`structSetEnumDropFn`, at the end of `structLayoutVariants`, on either path).
   A value typed as the enum dies as the variant it holds [Jon 26 Sep], so the
   enum has a drop exactly when one of its variants has anything to do as it
   dies (`itypeNeedsFinal`: a drop, which a variant has when it or a field
   finalizes or a field holds an owner), and
   each instance of a generic enum is asked on its own — `Option[i32]` has none,
   `Option[Fin]` one, `Option[&Fin]` none and stays a bare pointer. It is a
   function of the enum, `-drop` as a struct's is, owned by it so its symbol is
   ``E.`-drop` ``, public
   as a struct's is, and **not a method**: an enum's methods are its variants'
   (requirements on them, defaults cloned into them, generated for none as the
   enum's), so without `FlagMethFld` it is neither cloned nor required, and is
   generated for the enum as its static functions are. Its body is an empty
   block; generation builds the real one from the layout
   (`structIsGeneratedDropFn`, `genlEnumDrop`): the tag picks the variant, whose
   death runs in place — its drop, the owning references its fields hold
   among it. Nothing holding the enum by
   value is laid out before this: a type holding it while one of its variants
   is in flight is refused as a cycle (`ErrorNoSize`), so every holder's own
   drop sees the enum's.
   **So is its `==`, where its variants carry fields** (`structSetEnumEqFn`, right
   after the drop). A variant *carries fields* when it holds anything beyond the
   discriminant, the fields its enum has in common included
   (`structVariantCarriesFields`). The enum is given `-eq` when its namespace's
   `==` is the declared-and-refused one (`NoEqIntrinsic`, step 1a) and every variant
   that carries fields declares a `==` in its own namespace
   (`structEnumVariantWithoutEq` finds the first that does not, which is why there is
   none). `-eq` is a static function of two read-only references to the enum, public
   and owned by it, as `-drop` is, and its body is built in IR, already resolved,
   the way a program would write it: for each variant in order, `if l is &V { return
   r is &V and (l as &V) == (r as &V); }`, the comparison left out for a variant that
   carries nothing, and `return false` last. The narrowing is a recast and not a
   pattern, so it is not marked `FlagVariantNarrow` and the loan walk follows no
   borrow of it (a pattern narrowing a `ro` reference is followed, `castSumInterior`),
   for nothing can change the variant here, the body holding nothing but reads. References, so that an
   enum which moves is compared where it lies. The variant's `==` is called through
   the ordinary comparison of references, so a `==` taking its operands by value
   and one taking them by reference are both found, and one of the wrong shape is
   reported on the variant's own `==`, where the call is positioned. A comparison
   with an empty variant does not use `-eq` at all: it is a tag test
   ([fncall](fncall.md), `fnCallLowerEnumTagTest`).
   Unlike `-drop` it is *type checked as any function is* (no `TypeChecked` from
   birth), by the members walk of the enum, or on demand by the first call
   (`fnCallDemandCandidates`).

Steps 9 to 11 are `structCheckMembers`, run from the members queue:

9. Hold a struct declaring lifetimes to naming every borrow it holds
   (`lifeStructCheck`, `ErrorLifetimeUndeclared`), once every layout is done: a
   field's reference does not lay out what it points at ([Type
   Check](../phases/type-check.md), "A reference does not demand its target").
   Then type check every member in `nodelist` — methods, static functions, statics —
   under a walk state of this type's own, then each overload set it declares.
   An atomic value its layout refused has no member checked ("AtomicValue",
   below).
10. **Verify the traits' method requirements** (`structCheckTraitReqs`), now
   that every signature has its types: for each method of each trait in
   `traits`, the type's binding for the name must have the one candidate of the
   trait's signature — an inherited default satisfies that by construction, a
   generic one too: its copy shares the trait method's `GenericInfo` parameters,
   which is how it is told from a generic method the type declares itself, and
   that one is compared by `fnSigVrefEqual`, which finds no two uses of a type
   parameter the same (generic.md) — and a
   requirement with no body, inherited as such, is unmet in a struct; a trait
   may pass it on. **`Self` in the requirement is this type**, as it is in a
   default cloned in: `fnSigVrefEqual` is given this type as its `selftype`, so
   the trait's `o: &Self` is satisfied by this type's `o: &Self`. Not for a closed
   trait (`HasTagField` or `SameSize`, an enum among them), whose requirement a
   variant satisfies exactly as written, since a call through a reference to it
   dispatches by the tag with an argument of any variant; nor when a vtable is
   filled (`structMapVtableImpl`), whose slot holds the trait's own signature. An `extern` method is not such a requirement: it has no
   body here because it is defined elsewhere, as an include file declares a
   package's methods, and it satisfies the trait's requirement. **`RegionRef`, the
   built-in trait, has no methods to verify**: a type declaring it is held
   instead to the region methods' shapes (`regionRefCheck`), each
   optional and fixed in shape where present, which no requirement written in
   Cone can say ([What a region is](module.md)). Nor has `Traced`: a region ref
   declaring it is held to its `mark` by the same check, and any other type
   declaring it is refused (`regionTracedUseCheck`, `ErrorTracedUse`).
11. **An `is Copy` is verified** (`structCheckCopy`): a type declaring it that
   moves after all is `ErrorCopyMove`. Here, not at layout, because an enum
   moves when a variant does and its variants are laid out after it.

### Initializers

Every struct has an **implicit init**, taking its fields in the order they are
declared, by position or by name, a field left out taking its default. It has
no declaration: a construction it takes is lowered to the struct's literal
([literals](literals.md), "Construction").

A struct's function named `init`, or joining the overload name `init`, is a
**declared init**, and it fills its value in place: `fn init(self: &new, ...)`,
returning nothing (`fnDclInitCheck`, from `fnDclTypeCheck` once the signature
is checked; `ErrorInitDcl`, the body then skipped). `self: &new` on any other
function is `ErrorPermNew`, and so is `&new` anywhere but a signature's first
parameter named `self`: `fnSigTypeCheck` sets `refAllowNewPerm` around that
parameter alone, and `refTypeCheck` refuses the permission without it, putting
`uni` in its place. `fnDclIsInit` is the test the rest of the compiler asks:
a method whose `self` is `&new`.

**The implicit init always exists, and a declared init is preferred to it.**
A construction whose positional arguments a declared init and the implicit
one both take runs the declared one; two declared ones taking them is
`ErrorInitNone`, as an overload set's ambiguity is. "Take" is viability as a
call counts it, coercions of untyped literals included, so a declared init
with the fields' own shape -- or any whose arguments an untyped literal also
passes to the fields, since such a literal passes to any number type and an
integer one to `bool` -- takes every positional construction it is viable
for. The implicit init is reached by the fields' names, which only it takes:
inside a declared init, `*self = T(field: value)` fills the value
field-wise, and `*self = T(...)` whose positional arguments select the
init it is in is `ErrorInitRecurse` (`assignInitRecurse`), since filling self
would run that init again. Only that form is refused: a construction of the
same init elsewhere in its body -- a child value, or an allocation such as a
tree's node making its children -- is ordinary recursion, as a function's is.
Which init a construction calls is decided at the construction
(`typeLitNewCheck`), so an init is never called by name
(`fnCallFinalizeArgs`, `ErrorInitCall`).

A **region's** `init` and a lock **permission's** are declared inits of the
same shape taking nothing but `self`, run by an allocation on their parts of
the block ([What a region is](module.md)); `regionCheckInit` and
`permInitTypeCheck` hold them to taking nothing else, every other rule being
every init's.

What the init's body may do with `self` is flow's ([Flow](../phases/flow.md),
"An init's self").

### Move and Copy

`Move` and `Copy` are built-in traits [Jon 26 Sep], made in C beside
`RegionRef` (`corelib.c`, `newBuiltinTrait`) and reached by every module the
same way; neither has members. Every type has exactly one: the compiler
**grants** it from what it already infers, the `MoveType` flag that
`itypeIsMove` answers — a `final`, a field that moves, an owning reference that
cannot be aliased, an array or tuple of what moves — and a type may **declare**
one in its `is` list like any trait (first or not; either way it lands in
`traits`, which `structDeclaresTrait` asks):

- `is Move` marks the type `MoveType` at the end of its name resolution. It is
  the fourth route to move-ness, and the only one that says it outright; it
  replaces the retired `@move` attribute, which the lexer now reports as an
  unknown attribute naming `is Move`.
- `is Copy` is an assertion and changes nothing: refused (`ErrorCopyMove`,
  step 11) where the type moves anyway, and so where it declares `Move` too.
- `is Move if T is Move`, on a generic struct or enum, is decided per instance:
  an instance satisfying the condition is marked `MoveType` as it is cloned, and
  one not satisfying it lacks the entry, so it copies unless another route makes
  it move ([generic](generic.md), "Type check"). `Copy` takes no condition
  (`ErrorIsCondCopy`): a type copies wherever nothing makes it move.

The declared trait lives in `traits` and the grant in the flag, so a type is
asked "is it Move" through `itypeIsMove`, never by looking for `moveTrait` in
its list. A declaration reaches exactly as far as an inferred move does (type
check, step 6): up the base chain, so **a variant declaring it makes its enum
move** — if any variant moves, the enum moves [Jon 26 Sep] — and an implementer
declaring it marks its open trait too, as an inferred move always has. It never
reaches down: a trait declaring `is Move` does not make its implementers move. A
generic asks the question with `where T is Move` or `where T is Copy`; a
compile-time `if` is not built, and the expression `v is Move` is the variant
test, which refuses a value without a tag.

### What a container's element borrows cost it

Three more built-in marker traits [Jon 26 Sep; names provisional] say what a
borrow one of a container's methods returns costs the container, recorded in
`StructNode.lends` (`StructLends`) by `structLendsDeclared` at the end of name
resolution; a type declaring two of them is `ErrorInvType`. The loan walk reads
it ([flow](../phases/flow.md), "Calls"):

- none declared (`LendsLoaned`): the returned borrow keeps the receiver loaned,
  the Rust way, and the type is still shape-changing, as `ShapeChanging` below,
  when the compiler finds it so (`StructNode.shapeinf`; `shapeinfer.c`, flow's
  "Which types change shape"): one method writes storage the type owns and one
  returns a borrow, as a struct wrapping a `List` does;
- `NoLoanMut` (the arena) and `NoLoanRead` (a read-only borrow): only a pin,
  the container's life; a borrow of a `NoLoanMut` container itself only keeps
  it alive;
- `ShapeChanging` (`List`, `Deque`, `String`, `Dict`, `OrderedDict`, `Set`,
  `Pool`), an assertion the compiler checks against the type's methods and the
  free functions of its module that take it by reference (`ErrorShapeMark`): its
  elements may
  move. A borrow its method returns loans the receiver (so does a free function's,
  from an argument that is a reference to the type), and where the receiver
  is reached through a shared path that loan freezes the same path, as a
  local's does (`loanFreezeShared`): a change through the same name is
  refused. A change through another name, or a call that might make one, is
  refused too (`ErrorShapeReshape`; flow's "A change through another name"):
  every call made while the borrow is held is asked whether it could reshape a
  value of the type, and so is every store (`ErrorShapeStore`: the whole value, a
  value holding it, or an element that owns something, found by indexing it).
  An owning reference is asked the same of a borrow into what it owns, though it is no
  struct (`reshapeIsOwner`; flow's "An owner is a shape-changing value too").
  An enum with a variant holding more than the fields they share is one too
  (`siSumHasPayload`): a reference narrowed into a variant, or a borrow a free function
  returns out of an enum, is asked the same, and what reshapes an enum is the whole value stored
  over or swapped (`ErrorVariantReshape`). Its alternatives are writable: a `&uni` variable passed to a
  `&`, `&mut` or `&uni` is borrowed from, so a `self: &uni` method may be called
  repeatedly.

### CarriesRegion

`CarriesRegion` is the built-in marker of a type whose memory comes from a
region it is handed when it is made, and keeps (a growable collection; the
`collections` package's types and `pool`'s `Pool` declare it; names
provisional). The region is core's `MemRegion`, four function references
(allocate, resize, release, and the size an allocate gives) in a struct's first field, held as a `*MemRegion`;
`heapRegion()`, core's, is the program's one heap region, a static object that
conestd's `heapregion.c` defines with functions that forward to the raw blocks
layer ([What a region is](module.md): core's `RawBlocks`, which is the C
library's `malloc`, `realloc` and `free` today). The compiler knows `MemRegion` and `heapRegion` by
their names and their package (`coreIsRegion`, `heapRegionDclNameRes`,
`ir/stmt/intrinsic.c`, as it knows `sliceEq`), and no collection by name.

What the marker brings:

- **Its shape** (`structCarriesRegionCheck`, at the end of name resolution,
  beside `structLendsDeclared`): the type declares an init, and every init it
  declares ends with a parameter `region: *MemRegion` that has no default.
  Otherwise `ErrorRegionMark`. Where the type keeps the region, and what it
  does with it, are the type's own; a type that wraps another (`String`'s
  `List[u8]`, `Set`'s `Dict`) passes the region on to it.
- **The handover** (`ir/exp/typelit.c`): the region is the init's last
  argument. `typeLitInitViable` counts it as defaulted, so `List[i32]()`,
  `List[i32](100)` and the same through an allocation (`Rc[List[i32]]()`)
  select an init without it written, and `typeLitInitArgs` fills it in with a
  call of `heapRegion()` (`typeLitRegionArg`, type checked at the construction).
  A construction that passes one, `List[i32](100, r)`, is coerced to the
  parameter like any argument. A type's own literal, `List(null, 0, 0,
  region)`, is the implicit init and takes all its fields as written.
  The marker is general: any type may declare it, and a type that holds a
  collection passes its own `region` to the field's construction
  (`List[f32](n, region)`), so a composite's parts come from the one
  region it was handed.
  A construction whose head names a region value, `new arena[List[i32]](16)`,
  is `arena.alloc(List[i32](16))` ([literals](literals.md), "Construction"),
  and a CarriesRegion type made there that names no region is handed the
  region in the head's first field instead of the heap's: `typeLitNewInRegion`
  puts the head's `.region`, read from a copy of the head, in the construction's
  `methfld` as it makes it, `typeLitNewChecked` takes it as `hereregion`, and
  `typeLitRegionArg` uses it in place of `heapRegion()`. A region passed last
  in the arguments is still the one used. The arena's four words and its block
  are both the arena's.

### GcTraceElements

`GcTraceElements` (a provisional name) is the built-in marker of a type that
holds values in memory it points to -- a collection's block, a pool's slots, an
arena's allocations -- and so cannot be traced by its fields, which hold a raw
pointer. It says how a garbage collector reaches them. The type declares
`GcTraceElements` and one method, `fn gcTraceElements(self: &mut) I`, `I` a cursor
that declares `is Iterator[&mut E]`: a writable reference to each value it holds,
of a type `E` whose size is known where it is written. The compiler finds `E` from
the cursor's `next` (`structGcTraceElements`, `structGcTraceElementsElem`), and
holds the declaration to its shape at the end of the type's check
(`structGcTraceElementsCheck`, `ErrorGcTraceElementsShape`).

- **What it means for tracing.** The trace in the type's record runs the cursor
  until its `next` gives nothing, and traces each reference given as it traces a
  value of `E` (`genlTraceElements`), after the fields. A type needs tracing
  where `E` does, so `List[i32]` has no trace and `List[Gc[Node]]` has one; a
  raw pointer the type's own fields hold is covered by its `gcTraceElements` and
  does not make it untraceable (`itypeCannotTrace`, `HoldsAskElementsCovered`),
  which a pointer to a value that needs tracing, in a type declaring no
  `GcTraceElements`, does. A `GcTraceElements` type's `mem.writeRaw` and
  `mem.moveRaw` and `mem.moveRawInto` are not refused (`ErrorTracedRaw`); a call
  from a method of any other type is. Stores through `mem.writeRaw` are handed to a
  write barrier as any store is (`genlBarrierAt`), and a store of the whole
  collection is handed the barrier for each reference it holds, by the same walk.
  A move into the collection from another container (`appendList`, `appendSlice`,
  `joinPieces`) goes through `mem.moveRawInto`, which hands each value moved the
  same barrier; a move inside the collection's own block (`mem.moveRaw`) needs none,
  since a collector traces the block whole.
- **Core's `Array[T]` declares it.** Its `gcTraceElements` takes the slice reference
  `&mut Array[T]` a method of the body takes (an `ArrayRefTag` whose referent is `T`),
  which `structGcTraceElements` accepts for the struct named `Array` (`arrayTypeDcl`)
  and no other. That is what lets the body's methods place any `T` by `mem.writeRaw`
  (`reverse`, the sorts). A value of the body is never walked by address, since the
  address lacks the count (`genlTraceWalk` skips it); a slice reference is a borrow and
  traces nothing, so what is traced is whatever owns the elements: a list by its own
  `gcTraceElements`, a fixed `Array[T, n]` by its elements, and an owner of the body
  (`Uni[Array[T]]`, what `freeze` gives) by the count it carries (`genlTraceThrough`
  reads the pointer and count of the fat owner and walks the elements; before, such an
  owner of traced elements was reported as untraceable). The rule that a value behind an
  owner may not hold a reference into a collector declaring `writeBarrier`
  (`itypeCannotTrace`) does not refuse an owner of the body, since a write barrier hears
  of it: a store into an element is handed to the barrier as any store through a
  reference is, and a store of the whole owner into memory that is not a local is handed
  each element, by the same walk passing through the owner by its count (`genlTraceWalk`,
  `genlTraceThrough` under `genlTraceBarrier`; no `visit`). Any other owner behind which
  a barriered reference sits is still refused. (Bug 29: the owner's elements went unheard
  when it was stored; test `region_barrier_frozen_array`.) A type folding Array in with
  `use Array[T] via ...` names its own `gcTraceElements` in `but`, as `List` does.
- **One element type.** The cursor gives references to values of one type, so a
  type argument that holds a traced reference and is not `E` is held where nothing
  finds it: `Dict[K, V]` gives its values, and a key that holds a traced reference
  is refused (`ErrorTraceKey`), since a collector that moved it would leave it
  hashed where it was.
- **Many types.** An arena holds values of many types. Its cursor gives core's
  `Erased`, `{p *u8, rec *TypeRecord}`: the address of a value and its type's
  record, whose trace is the record's own (`genlTraceErased`). The arena puts
  each value whose type needs tracing (`mem.holdsTraced[T]()`) on a list of
  these, like its list of finalizers. `Erased` needs tracing wherever any
  region of the compile is traced (`regionTracedAnywhere`, noted as each struct
  is name resolved), so an arena is traced in a program with a collector and not
  otherwise.
- **Declared, not named.** The compiler looks for `gcTraceElements` as it looks
  for a CarriesRegion type's `init`: the trait is the declaration, and the method
  is the one thing it asks of a type that makes it. Nothing is a
  `GcTraceElements` type because of a method's name, or its type's: `List`,
  `Deque`, `Dict`, `OrderedDict`, `Pool`, `Arena` and a program's own container
  all declare it the same way. Two limits: the cursor's own finalization and
  lifetimes are not looked at (it holds borrows and is dropped without running),
  and a type declaring it is trusted to cover every value it points at.

### AtomicValue

`AtomicValue` is the built-in marker of a value changed only by atomic
operations, even through `imm` [Jon 26 Sep]; core's `Atomic[T]` declares it,
and the compiler knows nothing else of that type. What it brings:

- **Its shape** (`structAtomicValueCheck`, at layout beside
  `structCheckIsaFields`): a struct of exactly one field, which some atomic
  operation acts on — an integer of 8 to 64 bits, `bool` or a raw pointer
  (`intrinsicIsAtomicType`, the widest of the atomic intrinsics' classes).
  Anything else declaring it is `ErrorAtomicValueShape` (a trait, an enum, a
  variant, no field or several) or `ErrorAtomicValueType` (the field). A
  generic's instance is reported at the outermost place the program named it
  (`Atomic[f64]` in the program, not the field in core), and a refused
  instance's methods are not type checked (step 9), since each would refuse
  the same type again in terms of its body. Which operations a type offers is
  its own affair: `Atomic[T]` requires `T is Integer or T is bool or T is
  Pointer`, just what the marker admits, so another `T` is refused as an unmet
  requirement before the marker is asked; and its `add` and `sub` exist only
  where `T is Integer`, its bit operations only where `T is Integer or T is
  bool` ([generic](generic.md), "Constraints").
- **It moves**, as `Move` does, marked at the end of name resolution and at
  layout; `is Copy` beside it is `ErrorCopyMove` (step 11).
- **It spreads outward** (`itypeHoldsAtomic`, below): a global whose type holds
  one is never an LLVM constant ([Generation](../phases/generation.md)), and a
  `const` whose type holds one is `ErrorAtomicValueConst`.

### Hash

`Hash` is an ordinary trait, declared in core (`pub trait Hash { pub fn
hash(self: &, h: &uni Hasher); }`), that the compiler knows by its name and
package, as it knows `TypeRecord` (`coreIsHashTrait`, `coreIsHasher`,
`ir/stmt/intrinsic.c`). It is not one of the built-in markers: it has a method,
so a type that writes a `hash` of the right signature fits it structurally
too. What the compiler adds:

- **The grant.** `genericTypeIs` answers true of every integer type and `bool`
  (never a float) asked `is Hash`, and `nbrAddHashMethods` (`corenumber.c`)
  gives each a `hash` method so a generic's `key.hash(h)` reaches something:
  [intrinsic](intrinsic.md), "An integer's and bool's `hash`". It answers true
  of `Uni[str]` and `Rc[str]` too (`genericIsTextOwner`), which have no method of
  their own: a call on one reaches `str`'s `hash` through the text it lends, so a
  generic hashes a key it holds by reference as `(*key).hash(h)`: a method call
  reads through one reference, and `&Uni[str]` is two. A struct field of that
  type is supplied like any other: `structHashCheck` accepts a reference-tagged
  field type that `genericTypeIs` answers true for, which is only an owner of text.
- **An `==`.** A type declaring it with none is `ErrorHashNoEq`, whether or not
  it writes a `hash` (`structHashCheck`, at layout beside `structAtomicValueCheck`).
- **The supplied `hash`.** A struct declaring `Hash` that writes no `hash`
  inherits the trait's requirement bodiless (`structInheritTrait`), and
  `structHashCheck` fills it in: a block of `self.field.hash(h)` for each field,
  in order, built resolved against the requirement's parameters, so type check
  reaches it as it would a written body, and a supplied struct's field reaches
  that struct's own. Fields, never bytes: padding is undefined, and a field's
  own `hash` may feed less than its bits. A generic's instance is supplied when
  it is laid out, where its field types are known. It is refused, by field,
  where the field has no hash that agrees with its `==`: a float is
  `ErrorHashFloat` (NaN is not equal to itself, -0 is equal to 0), and any type
  that is not `Hash` — a struct that does not declare or fit it, a reference or
  slice, a tuple, a pointer, an enum that does not declare `Hash` — is
  `ErrorHashField`. A fixed array is asked what it holds, through any depth of
  arrays: `.hash(h)` on an array whose elements are `Hash`, in any body, is
  lowered to core's `mem.arrayHash` (`fnCallLowerArrayHash`), which feeds each
  element in order. An array is still not `Hash` to a bound. An enum that
  declares `Hash` is accepted as a field, and the
  supplied `self.field.hash(h)` calls its own `hash`. (Until row 671 every enum
  field was refused, from when no enum could be `Hash`; an enum also carries the
  trait flag, which the old test excluded.) A refused
  struct is given an empty body so nothing more is said of it. A variant and a
  trait are not supplied by this check. An enum that declares `Hash` and writes
  no `hash` is supplied one by the parser (`parseEnumSupply`, below, "An enum
  that lists `Eq` or `Hash`"); one that writes its own is kept.

### Eq, and the `==` it supplies

Core's `Eq` (`pub trait Eq { pub fn `==`(self: &, o: &Self) bool; }`) is known
by name and package (`coreIsEqTrait`), as `Hash` is. It requires the method by
the name `==` itself, so a struct's own `==` fills it, and the requirement a
type inherits bodiless (`structInheritTrait`) is found at `eqName`.

- **The supplied `==`.** A struct declaring `Eq` that writes no `==`
  (`structEqCheck`, at layout after `structHashCheck`) has the inherited
  requirement filled: `return &self.f1 == &other.f1 && &self.f2 == &other.f2 ...`
  in field order, `true` for a struct with no field. The fields are lent
  because the supplied `==` takes `&Self` (so does every method of `Eq`), and a
  field's own `==`, whether written for references or for values, is selected
  through them. A mixin field is skipped. A float is allowed, its `==` being
  IEEE's.
- **Refusal.** `ErrorEqField`, at the field, where `structEqFieldHasEq` finds no
  `==` against its own type: a number and a raw pointer have one, a struct that
  satisfies `Eq` (`genericTypeIs`) or has a `==` in its namespace (an instance's
  conditional `==` is absent when its clause fails), and a reference or slice
  to such a type, which `==` reads through; a fixed array and a tuple of two to
  four elements where each element does (compared element by element, as `==`
  on the array or tuple is); a function type, a virtual reference and an array
  or slice of tuples (`==` on two arrays compares no tuple elements) do not. A
  refused struct is given a body that says false so nothing more is said of it.
- **A field that points compares by pointee** (row 822; run test
  `struct_eq_ref_fields`). `&str` and `&List[i32]` compare through the reference,
  `Rc[imm, S]` and `Uni[S]` through their owner to the `S`, so equal contents at
  different addresses are equal. A raw `*T` (`PtrTag`) compares by address: it has
  no pointee the compiler may read (see `doc/manual/safe-intrinsics.html`), and the
  derive does not look through it. `Option[&str]` is refused today
  (`ErrorEnumEquality`, 1095; test `struct_eq_ref_option_refused`; row 1398 makes
  it derive).
- **Not supplied by this check** for a variant or a trait. An enum that declares
  `Eq` and writes no `==` is supplied one by the parser (`parseEnumSupply`,
  "An enum that lists `Eq` or `Hash`"), taking `&` as `Eq` requires. An enum
  that does not declare `Eq` keeps the compiler's by-value `==`
  (`structEnumAddEquality`), so `a == b` on two values compiles, but it is no
  `Eq` bound; a `==` in the enum's own namespace (written, or supplied) stops
  `structEnumAddEquality` from adding its own.
- **Number types and `bool`** satisfy `Eq` by their built-in `==`
  (`genericNumberFits`, the route `Ordered`'s `<=>` takes); no compiler change
  beyond L2's was needed. A struct whose `==` is written by value
  (`fn `==`(self, o: Id)`) does not satisfy `Eq`, since a trait cannot hold `Self`
  by value (Error 1069).
- **`Option` and `Result`** have a conditional `==` of their own in core
  (`where T is Eq`, and `E is Eq` for `Result`), taking `&` of the enum. The
  enum's compiler `==` (`NoEqIntrinsic`) is then replaced, and a comparison with
  an empty variant (`x == None`) still asks the tag alone: `fnCallTypeCheck`
  and `fnCallLowerRefCompare` try `fnCallLowerEnumTagTest` for any enum
  receiver before the enum's own method is looked for.

### Clone, and the `clone` it supplies

Core's `Clone` (`pub trait Clone { pub fn clone(self: &) Self; }`) is known by
name and package (`coreIsCloneTrait`), as `Eq` is.

- **The grant.** Every type that does not move is `Clone` (`genericTypeIsHow`,
  beside `Copy`): numbers, `bool`, a Copy struct, tuple, array, pointer, and a
  read-only borrow (`refIsCopyBorrow`: `&T`, a slice, a virtual reference; its
  clone is the same borrow). Not `&mut`, which the compiler lets alias and so
  copies, nor `&uni`, nor an owner. The grant has no method of its own to
  call: `x.clone()` on a Copy type with no `clone` of its namespace is the value
  (`fnCallCloneCopy` in [fncall](fncall.md): the call is replaced by its
  receiver, read through its borrow when it is one).
- **The supplied `clone`.** A struct declaring `Clone` that writes no `clone`
  (`structCloneCheck`, at layout after `structEqCheck`) has the inherited
  requirement filled: `return Self(self.f1.clone(), self.f2.clone(), ...)` in
  field order, built as a construction (`fnCallMarkConstruction`), so the fields
  clone by their own `clone` or, for a Copy field, by the grant; a read-only
  borrow field is copied as it lies. A mixin field is skipped, as for `hash` and
  `==`: it is the placeholder for a trait named in `is`, which holds no storage
  (the fields the trait requires are the struct's own and are cloned as fields),
  and an enum variant cannot declare `Clone`, so no derive satisfies a mixin that
  stands for data.
- **Refusal.** `ErrorCloneField` (1577), at the field, where the field's type is
  neither Clone by `genericTypeIs` nor a Copy array, tuple, vector or pointer
  (a struct that moves and has no `clone`, a unique owner, a `&mut`). The
  struct gets a body whose value is already an error, so nothing more is said.
- **Core and collections.** `Option` and `Result` have an `inline` conditional
  `clone` (inline, so no instance of the enum compiles one unasked, as `==`);
  `List` and `String` have `clone`. `List`'s `resize`, `appendSlice` (two
  overloads: the block copy where `T` is Copy, a cloning loop where it moves and
  is Clone) and the dictionaries' `getCopy` are present where `T` is Clone.
- `=` never clones; no copy or move calls a `clone`.

### Serialize and Deserialize, granted to the numbers

Core's `Serialize` and `Deserialize[T]` (`coreIsSerializeTrait`, `coreIsDeserializeTrait`, by
name and package; the second is told in any instance) are opt-in as `Hash` is. The trait methods
are bodiless and required. A struct that declares `is Serialize` and writes no `serialize` is
given one (`structSerializeCheck`, beside `structHashCheck`) that calls core's `serializeRecord`,
the record walk over `#fields`; one that declares `Deserialize[Self]` and writes no `deserialize`
is given a call of `deserializeRecord[Self]` (a float record is given the two float-record
functions in their place: below). A method the generic writes under a `where` its
instance does not satisfy is written all the same (`structTemplateWrites`): no body is supplied
for it. (A static `deserialize` is not inherited like a
method, so `structInheritTrait` makes the exception for this trait.) A field that is not
`Serialize` (for the read: that does not declare `Deserialize` of itself, or is not a number or
bool) is refused at the field, `ErrorSerializeField`, naming it and its type, and the struct gets
an empty body. `Deserialize[X]` with X not the struct, and no `deserialize` written, is
`ErrorDeserializeSelf`. A type that declares neither lacks the method.

**A float record takes the block** (`structFloatRecordCheck`, the one place that decides). It is a
struct with at least one field, every field an `f32`, an `f64` or a float record itself, laid out with
no padding between or after them, and not a variant or a `unionc`; its supplied `serialize` calls core's
`serializeFloatRecord`, which offers the format the record's memory (`Serializer.floatBlock`) and walks
it where that answers false. Its supplied `deserialize` calls `deserializeFloatRecord`
(`Deserializer.floatBlockInto`) where the same holds and it declares no `final`, which would run on the
zeros made to be read into when the format declines them. A declared `init` is no matter, since the walk
does not run it either. The two uses are kept apart (`StructNode.floatrecord`): a field
whose struct writes its own `serialize` leaves the holder walked when written, and still a block when
read. A field's struct not yet checked counts as none, so the holder is walked. Every other struct's
body is the walk. A list's elements each ask for themselves.

Core's `Option[T]` declares both under `if T is Serialize` / `Deserialize[T]`, with bodies of its
own (`inline`: an enum's non-inline generic method is not emitted for another module's instance).
**An enum that declares them and writes no body is given one as source text** (design chat's
ruling, 17 Nov 2026: the compiler writes the body, and no `#variants` fact is added).
`parseEnumSupply` (`parser/parsetype.c`), run once an enum's braces are read, writes `serialize`
(a `match self` calling `unitVariant`, or `beginVariant(.., 1)` then `serializeValue` of what a
`V(T)` variant holds, or `serializeRecord` of a record variant's fields, then `endVariant`) and
`deserialize` (`beginVariant`, `matchVariant` over a core `VariantTable` of the names joined
by `|`, `+` leading a variant that holds a value, then each variant's read) as an author would write
them, and reads that text as items of the enum's braces, so the rest of the compiler meets a method
written by hand. A generic enum's methods carry `where T is Serialize` (`Deserialize[T]`) for each
parameter. It supplies nothing for an enum that writes the method itself, that has fields in common
or lifetimes, or that extends another. The trait is found by its name in the `is` list, as the
supplied text names core's functions. Variant text for a `V(T)` payload type is kept as written
(`parseVariantTextNote`). The text read is `<supplied by the compiler>` in a diagnostic.

**An enum that lists `Eq` or `Hash`** (Jon's yes to Question 18, 22 Nov 2026; opt-in) is
supplied by the same function: `==` taking `&` (`self: &E, o: &E`) when `Eq` is listed and no `==` is
written, `hash` when `Hash` is listed and no `hash` is written. For an enum whose variants carry nothing,
each reads the variant's position in the enum's list into a `u32` with a `match`; `==` compares the two,
`hash` feeds the one with `writeU32`. For an enum with a payload variant, `hash` is one `match` that
feeds each variant's position and then each payload field's `.hash(h)` in field order (a `V(T)` variant
feeds T's), and `==` is a `match` of `self` over a `match` of `o`, true for the same variant with every
payload field `==`. A generic enum's methods carry `where T is Eq` (`Hash`) for each parameter. The payload
methods are marked `FlagDerivedBody`, and `structEnumDeriveCheck` (type check, after `structEqCheck`)
refuses a payload field with no `==` (`ErrorEqField`, for `==`), a float or a type that is not Hash
(`ErrorHashFloat`, `ErrorHashField`, for `hash`), at the field, with `structHashFieldOk`, the check a struct's
fields get; a refused body is replaced so type check says nothing more of it. An enum that lists neither gets nothing, so it stays not `Hash`, and its by-value `==` is
unchanged. Because the supplied `==` is in the enum's namespace, `structEnumAddEquality` leaves it be;
`a == b` on two values then calls it through `&`. Fields in common, an extension and lifetimes
exclude an enum as for `Serialize`.
The library enums that declare both: json `ErrorKind`, `Event` (the reader's) and `Json` (with its
`Member`), http `Method`, `Version`, `BodyKind`, `ErrorKind`, `ErrorScope`. Core's
`DataErrorKind` does not: declaring it breaks `collection_bounds_fixed` and `module_build_lib`. Quic's
`Event` does not: its `Data` variant holds an `IoBuf`, which is neither `Serialize` nor `Deserialize`.
The record read fills a field its text never gave from core's private `MissingField`
deserializer: `readNone` answers true and every other read the Missing `DataError`, so an
`Option` field becomes `None` and no field type is tested by name.
The one grant (`genericTypeIsHow`, beside Hash's) is to every number type, floats included,
and `bool`, not `char`: `Serialize` always, `Deserialize[X]` only where X is the number itself.
It has no method of its own, so a generic reaches a number through core's `serializeValue` /
`deserializeValue`, whose number branches are the bodies, never through `x.serialize(s)`.
`serializeValue` and `deserializeValue` take `where T is Serialize` / `Deserialize[T]`, so a
type that declares neither is refused at the call by the ordinary bound; a conditional
instance's refusal names the condition (`Bag is Serialize only where T is Serialize, and that
is false for T = Plain`).

### Default, and the `T()` it supplies

Core's `Default` (`pub trait Default {}`, no method) is known by name and package
(`coreIsDefaultTrait`). A trait with nothing to ask is a marker (`genericTraitIsMarker`):
a struct is `Default` only by declaring it.

- **The grant.** Every number type and `bool` (`genericTypeIsHow`, not `char`). Their
  `T()` is a zero literal, made where a construction of a number with no arguments
  is type checked (`typeLitNewChecked`); a number given arguments is still `ErrorNewType`.
- **The supplied `T()`.** A struct declaring `Default` that has no `init`
  (`structDefaultCheck`, after `structCloneCheck`) is constructed by its implicit init:
  a field left out takes its declared `= value` (constants only) or, where it declared
  none and its type is `Default`, a fresh `FieldType()` (`structFieldDefault`, built by
  `typeLitFieldFill` for each literal, since the shared `= value` node is a constant). A
  struct with an `init` is made by it and nothing is supplied; the collections declare
  `Default` for their `init`s whose last argument, the region, a construction may leave out.
- **Refusal.** `ErrorDefaultField` (1575), at the field, where it has no `= value` and its
  type is not `Default`.
  A struct that declares `Default` and writes an `init` is refused (`ErrorDefaultInit`, 1578, at the
  struct) unless one of its inits can be called with no arguments (`typeLitZeroArgConstructible`:
  parameters with defaults and a CarriesRegion type's last region may be left out).
- **Regions.** A generic `T()` has no region argument, so a `CarriesRegion` type is made in
  the heap's (`typeLitRegionArg`); a container that makes a `V` of its own writes `V(region)`.

The algorithm, `Hasher`, is core's Cone source (`mulFold` in
[intrinsic](intrinsic.md) is its one intrinsic); its seed comes from conestd
(`cone_hashSeed`, `packages/conestd/hash.cone`).

## Name folding

A field's `use` clause (`FoldClause`, on the `FieldDclNode`) admits names of
the field's type as names of this type. The language is in
[mod-extensibility](../../../../doc/manual/mod-extensibility.html); this is the
mechanism, in `structFoldExpand` and what reads its results.

**What every fold site shares lives in `ir/stmt/fold.c`**, lifted there when a
module's global became the clause's second kind of source: the declaration behind
a type expression (`foldSourceDcl`), a star clause's items and its `but`
(`foldStarItems`, `foldExcluded`), and which members a star admits
(`foldAdmitsOwn`). A `but` is checked against the same predicate: a name the star
would not admit (private, a lifecycle method, a static in a member fold, a field or
alias in a sibling fold) is an error, since there is nothing to leave out; a private
name a sibling has from the base is reported as the base's (`foldStarItems`' `base`).
A name the folded *instance* lacks only because its member's `where` does not hold
for these arguments is still a name the generic declares, so `but` tolerates it
(`foldStarItems`' `src`, asked for its template by `genericTypeTemplate`); a name
the generic never declared stays an error (`ErrorNoMbr`).
What stays here is what the *site* decides — the copy with its
hop, the receiver shift, the eligibility rules — because that is where the sites
differ.

**Two kinds of entry, by what a fold has to do with them.** A folded *field*
becomes a **copy** in this type's namespace: a `FieldDclNode` carrying the
field's own type, permission and index within its own type, plus a `hop` to
the field of this type it is reached through. A fold of a fold copies the whole
chain — `A` folding `b` through `a`, where `B` had folded `b` through `c`,
gets a copy of `c` hopping to `a` and a copy of `b` hopping to that — so the
chain always ends at a declared field of this type, and only the outermost copy
is entered under the local name. A folded *method, overload set or macro
method* becomes an **alias** (`AliasDclNode`): a local spelling and a target,
a member name use bound to the declaration. The method itself is untouched.
Jon's rule, and why the two differ: position lives in field nodes and only
there; a method has no position, so what it needs is a receiver, and the
receiver is data, found through the field's clause.

**Expansion**, in field order once every trait's members are in place: the
field must be `pub` (`ErrorNotPublic`), its type a struct that is not a trait
or an enum (`ErrorBadFold`, the enum tested first because it carries
`TraitType` too) and complete — not this type, not one still being resolved
(`ErrorCircular`). For `use *`, an alias is made for every public member of
the source's namespace, its own copies and aliases included so a fold chains,
less what `but` names (`ErrorNoMbr` for a name the source lacks, and
`ErrorNotPublic` for a private one, which the star never admits) and less
`Self`, the statics, macros without `self`, and the source's own `final` and
`clone`. Then each item: the name looked up in the source (`ErrorNoMbr`), must
be public (`ErrorNotPublic`), resolved through the source's own aliases, and
sorted by tag — a field is copied, a member method or macro binds the alias, a
static or anything else is `ErrorBadFold` — and entered in the namespace,
where a name already taken, by a declared member, an inherited one or another
fold, is `ErrorDupName` at the fold. Name resolution hooks each entry as it
lands, so a method body may name it bare.

**Reading an entry.** Every site that reads a namespace binding resolves an
alias to its declaration first, by one function, `aliasDclResolve`:
`iNsTypeCandidates` (so overload selection, trait conformance and vtable
matching), `fnCallLowerMethod`, the macro-method probe in `fnCallTypeCheck`,
`borrowRefIndexDispatches`, the `isTrue` coercion, and `nameUseGetDcl` for a
use bound to an alias. Visibility is *not* resolved: it is the alias's own bit,
public by construction. A copy needs no such step — it carries the tag, type
and permission every reader wants — so the sites that only read type or
permission are right unchanged, and only the sites that build an access or an
offset look at the `hop`. Why a copy keeps the field tag rather than a tag of its
own, measured 20 Sep: of the 23 `FieldDclTag` tests in the compiler, 17 walk the
fields list (which a copy is never in) or are generic dispatchers that want a copy
to behave as a field; of the six that reach a member through `namespaceFind`,
three only read type or permission, and three build an access or an offset. A
separate tag, so those sites would fail loudly, was Penny's first instinct and was
withdrawn once they were found by reading.

**Building the access** is `fnCallFieldAccess`: for a copy, an access per hop,
root first, then one for the copy itself — the nesting the hand-written path
produces, so borrowing, permissions and generation see the true target. The
field arm of `fnCallLowerMethod` calls it; a bare `self.x` arrives there through
`nameUseTypeCheck`.

**The receiver of a folded method** is found from the clauses, read in place
(`structFoldReceiver`): the field of this type whose clause admits the name,
then on into that field's type where the name is folded there too, then the
call continues exactly as today from overload selection. A reference receiver
dereferences and reborrows the field it lands on with the reference's own
permission, so `(&mut car).thrust()` reaches `thrust(self: &mut)` as
`(&mut car.engine).thrust()` does; a field that is itself a reference is the
receiver as it stands; a value receiver stays a value, which reaches a method
taking `self` by value. The fold adds no borrowing rule the language lacks.

**A generic instance expands its clauses in type check**, since a field of type
`T` has no declaration until the instance exists (`cloneFieldDclNode` clones the
clause unexpanded; a star clause makes its items over). The template's own
bodies were resolved before that, so a folded name of such a field is reached as
`self.name` inside them, as an inherited member of a generic trait is.

**Generation is untouched except the vtable.** A folded field never fills a
slot (`structAddVtableImpl` refuses a copy, as `structMatches` does). A folded
method fills one through a thunk: `structAddVtableImpl` records the field path
beside the method (`VtableImpl.foldpaths`), and `genlVtableThunk` emits a
function of the slot's own type that shifts the receiver one hop per field — an
address for a field held by value, a load for one held through a reference —
and tail-calls the method. Spelled `nameVtableThunk`, after the type, the trait
and the slot; nothing in the language can name it. The direct call has no
thunk: the compiler knows the type and shifts the receiver at compile time.

### Matching

`structMatches` answers two unrelated questions, and the second one is under
"Substitution" below. For subtyping it refuses anything but "a trait is a
supertype of a struct".

- **Fast path**: if the target is `SameSize`, walk the source's base chain
  looking for it — found means `CastSubtype`, since the supertype's fields are a
  prefix.
- **Under `Coercion`, that is the only path.** A by-value coercion works only
  through a same-size base, which is why an `@unsized` enum has no by-value form
  at all: the free recast rests on every variant already being the enum's size.
- **Structurally**, otherwise: every method of the target must have a
  signature-matching counterpart — a folded method counts, through its alias.
  Then `Monomorph` compares fields **by name, order irrelevant**, while
  `Regref` requires a positional, same-named **prefix**; a folded copy satisfies
  neither, since it is not a field of the type. So width subtyping always;
  depth subtyping only where no conversion is needed.
- **The prefix `Regref` needs is the declaring type's own fields.** A trait
  contributes none, so what makes the comparison succeed is that the type declared
  them — which `is` verified at the declaration, and which a structural
  conformer happens to satisfy. That is the whole difference this comparison sees
  between the two, and it sees none: a nominal declaration is checked earlier, not
  matched differently.

**`structVirtRefMatches` mutates.** Asking whether a struct conforms to a trait
also *registers* the vtable implementation — which is why narrowing a
`&<Shape` back to a structural conformer works at all. Its failures are silent;
the diagnostics are commented out.

**A virtual reference that may write is invariant in its fields' types.** The
structural field comparison above accepts a field of a narrower type than the
trait gives it (depth subtyping with no conversion: a `Shape.Circle` for a `Shape`,
a non-nullable reference for a nullable one), which is sound for a view that only
reads. `refvirtMatchesRef` therefore asks `structVirtRefFieldVariant` after
`structVirtRefMatches` accepts, when the reference's permission has `MayWrite`
(`&<mut`, `&<uni`, `Uni[Trait]`): each public field the trait requires must be the
type the trait declares, in the struct, or in every variant of a trait or enum
(`ErrorVtableField`, said by `fnSigVrefFieldRefusal` at an argument, an initializer
and an owner's making). Without it, `h.item = Shape.Square(9)` through a `&<mut Holds`
of a `Ring` whose `item` is a `Shape.Circle` left a Square in a Circle's field. A
plain `&mut` reference is already invariant (`refMatches`), and a generic's instance
is checked against the concrete type, so only the virtual reference needed it.
`trait_typecheck_vref_field` pins the refusals and `trait_vref_field` the read-only
view and the exact-type write.

## Enrichment

`extends` names a concrete base whose members become this type's, and whose
values and this type's substitute for each other freely. The language is in
[mod-extensibility](../../../../doc/manual/mod-extensibility.html); this is the
mechanism, in `structEnrichFromBase` and `structExtendsEquiv`.

**It is a name fold, bar the value's lifecycle, and that is the whole finding.**
One representation means a base method already takes exactly the right receiver,
so there is no clone to make, no signature to retype and no receiver to shift.
Beside the field fold above, the two are the same operation reached from opposite
ends: a field's clause reaches the *part*, so it needs a hop and a receiver
rewrite, and an enrichment *is* the whole, so it needs neither. Measured: a base
method is one symbol however many types reach it, where an inherited trait default
is a copy per implementer (`struct_extends`, `a-base-method-is-not-cloned-per-enrichment`).

**Three things are not aliases.** The base's **fields are copied**, because a field
node carries its index and its own check state and each type lays its own out;
the copies are this type's declared fields in every respect, so they satisfy an
`is` field requirement, fill a vtable slot and are constructed positionally
exactly as fields written here would be. And what the base's own **fold clauses**
admitted is left alone: the clause travels with the field it is written on, is
cloned unexpanded (`cloneFieldDclNode`) and is expanded again here against this
type's copy of that field — which is what keeps a folded name's hop pointing at a
field of the type that holds it. So the base's delegated names come across too,
and nothing about them is re-pointed by hand.

And the base's **`final` and `clone` are cloned** (`structEnrichLifecycle`), with
`Self` retyped to this type, exactly as a trait's default is cloned into an
implementer (`structInheritTrait`). They are the value's own lifecycle rather than
something a call reaches: `structSetDropFn` reads `final` off this type's
namespace expecting a method whose receiver is this type, and the drop function it
generates is this type's, called for every value typed as it. An alias would be
read there as a malformed `final`, and leaving them out would leave the base's
finalizer unrun for every value typed as the enrichment. So the copy is this type's
own method, spelled after it (`LoggedFile.final`), and a value is finalized by the
same body under either name; a `clone` written against `Self` hands back the
enrichment. The drop this type generates is built exactly as the base's is: its
copy of `final` first, then each field that finalizes — and those fields are the
base's, since an enrichment adds none. The body is bound in the base's scope, so a
private method of the base called bare from it runs on the enrichment's receiver,
which substitutes. What is copied must be unlowered, and in type check the base's
own methods no longer are, so there the copy is taken from what the base set aside
(`lifecycle`; see Hazards). Measured in `struct_extends_lifecycle`, and across a
module boundary in `struct_extends_import`. Neither folds from a **sibling**: a
type folding one has its own copy from the base they share.

The base's **declared `Move` and `@opaque` flags are carried** (`MoveType`,
`OpaqueType`, `DeclaredOpaque`, OR'd onto this type as the members are taken).
What the base's fields and `final` make of it is inferred again from the copies
at layout, but a declaration exists only as the flag set on the base, and the
carry is what makes an enrichment of a type declaring `is Move` move and one of
an `@opaque` type refuse a value. Measured in `move_flow_infection` and
`move_success` for `Move`, and `struct_typecheck_nosize` for `@opaque`. An
enrichment declaring `is Copy` over a base that moves is refused
(`move_typecheck_copy`).

**Every other member becomes an alias** — methods, overload sets, macro methods
and statics alike, private ones included, under the base's own visibility. A
static keeps its owner and its signature, so the base's factory reached as
`Gauge.make()` still hands back a `Meter`; binding that value to a `Gauge` is how
a value of an enriched type is obtained from a library that never heard of the
enrichment.

**What the enriching type may not do**: declare a field (`ErrorExtendsField`,
which is what keeps the representations identical — a field that owns a resource
included, so what its values finalize is exactly what the base's do), or declare a
name the base already has (`ErrorExtendsOverride`, whether the base's is a field or
a method, and a `final` of its own over the base's among them) — one value would
otherwise mean two things, depending on which name reached it. An enrichment of a
base that declares no `final` may declare one, since that is not an override
(see Hazards for what it costs).
**What may be enriched** is a concrete struct and nothing else: not an
abstraction, which holds no value; not an enum, where adding is adding variants and
only another enum may (see "An enum extending an enum"); not a variant, whose fields
are its enum's; not a number type. A cycle, including
a type naming itself, is `ErrorCircular` at the clause.

### Substitution

`structExtendsEquiv` is the whole rule: two types substitute for each other
exactly where `structExtendsRoot` — the bottom of the `extends` chain — answers
the same declaration for both. So it covers a chain of any depth and two
*siblings* that named one base, and it answers about the declarations rather than
about the shapes. **The declaration is the licence; identical representation is
only the argument for why the licence is sound.** Two look-alikes that named no
base have no licence, and nothing lifts through a container.

Three places read it, and each is a different half of "in both directions at no
cost":

- `structMatches`, ahead of its trait test, answering `CastSubtype` under every
  constraint including `Coercion` — a by-value crossing is a recast, which
  `genlRecast` lowers through a store and a load, the sizes being equal by
  construction.
- `refMatches`, in the **invariant** `&mut` case, as one of its two exceptions
  to invariance (the other is a variant to its `@unsized` enum,
  [references](references.md)): neither type adds state the other could break, so
  a write of either through a reference to the other stores one representation.
  It answers `CastSubtype` rather than the permission's own verdict, because the
  two are still distinct types and the pointer has to be recast — without it
  generation passes a pointer to one where the signature says the other, which
  LLVM's module verifier rejects and a plain compile does not.
- `structFindSuper` and `structRefFindSuper`, where either name stands for both,
  so an inferred type in common is whichever was seen first.

⚠ **It answers about two distinct declarations only.** One declaration is not
substituting for anything, and every caller asks that question first (its
`assert` says so). `cast.c`'s narrowing check is the one where it matters: a
copy of an enum's default narrows a variant to itself, and a yes there would
swallow the diagnostic that says a variant is already as narrow as it gets.

### Sibling folding

A `use` in a struct's body folds in a **sibling**: another type that declared
this type's base. So one base plus two libraries that each enriched it become one
type, declared once, in the namespace of whoever needs it and without either
library being touched. The language is in
[mod-extensibility](../../../../doc/manual/mod-extensibility.html); this is the
mechanism, in `structUseSiblings` and what it calls.

**The shared base is the whole licence, and it is the substitution rule above
doing the work.** A sibling's method takes a receiver of the sibling's type, and
this type's values substitute for that type because both declared one base — so
`structExtendsEquiv` answers at the call and there is nothing else to do. Which
is why the fold makes **only aliases**: no field copied, no receiver shifted, no
signature retyped, no body cloned. `structUseSiblingEligible` is therefore the
only new rule, and it asks one question — does `structExtendsRoot` answer the same
declaration for both — plus what cannot be a sibling at all: a type with no base
of its own to share, an abstraction, an enum, itself, and **the base or anything
along the chain down to it**, which `extends` has reached already so that folding
it would collide on every name rather than add one. All `ErrorUseSibling`.

**Only what the sibling declares itself folds** (`structUseSiblingOwns`). A field
in its namespace is the representation both types take from the base, so it is a
field here already; an alias there is what the sibling took from that same base or
delegated through a field of its own — the first arrives here by the same route,
and the second is reached by naming the type it came from. What is left is the
sibling's own contribution, which is the reason to name it; a listed item that
names anything else is `ErrorBadFold`.

**Otherwise it is the field fold's rules, read off the same `FoldClause`.** A
name the sibling lacks is `ErrorNoMbr`, in the list and after `but` alike; a
private one is `ErrorNotPublic`, in the list and after `but` alike, because a sibling is inside the *base's*
encapsulation boundary and not inside this type's, so what it declares privately
stays its own; `final` and `clone` are its values' lifecycle and do not fold,
ahead of the visibility check since that holds whether they are public or not; and
a name already taken — by a declared member, an inherited one, the base's, or
another sibling's — is `ErrorDupName` at the clause, **which is the collision this
construct exists to let one declaration settle, with `as` or `but`, without
touching either source.** A static folds and keeps its owner, as it does from a
base: aliasing is what a static fold means everywhere, and `Rich.origin()` still
hands back the base type.

**A sibling still being resolved is `ErrorCircular`** at the clause, reported on
whichever of a mutually folding pair was reached by demand.

**Nothing in generation changes.** There is no thunk and no vtable case of its
own: an alias resolves to the sibling's declaration, and the call is a direct call
to it with the receiver recast, exactly as a call on a value of the sibling's own
type is (`struct_use_sibling`, `a-folded-method-is-not-cloned-per-folding-type`).

### Lending a body

`use str via view;` in a struct's body folds in the **body the type lends**: the
public methods of `str` become names of the type, each reached through the
borrow the type's own `view` method gives. The language is in
[mod-extensibility](../../../../doc/manual/mod-extensibility.html#lend), "Delegating to a view the type lends";
this is the mechanism, built generally and applied today to
collections' `String` (`str`'s methods are written once, in core) and `List[T]`
(`use Array[T] via view;`, `Array[T]` being core's generic body of a run-time
length: its instance is the body, found as a clause's sibling once the list's
instance is made).

**It is a sibling clause with a `via`.** The parser (`parseUseSibling`) reads
`via` as the connecting word only here, after the type the clause names, and
holds the method name in `FieldDclNode.via` on the same field-like node a
sibling's clause is held in (`StructNode.siblings`), so cloning, printing, the
include file and the expansion order are the sibling's. `structUseSiblingExpand`
branches on `via` to `structLendExpand`, which needs the body complete as a
sibling is, and the lending method to be a method the type declares
(`ErrorLend`, as are an enum, a trait, or the type itself as the body).

**A clause may name up to three lenders.** `use Array[T] via view, viewMut, viewUni`
holds the names in `FieldDclNode.via`, `via2` and `via3` (a name-table slot can hold a
field where a variable is expected, and `varDclHook` reads `scope`; both nodes begin with
the shared `DclScopeHdr`, so fields may be added anywhere after it). Which permission each lender lends is read from the borrow its signature
returns (`structLendLenderClass`: `&mut` is 1, `&uni` is 2, anything else 0), never from
its name, and a lend names at most one lender of each class (`ErrorLend`). A method is
reached through the lender of the class its receiver asks for
(`structLendReceiverClass`, the permission of the first parameter's borrow; an overload
set takes its weakest candidate's, so a set with a reading member is reached by the read
lender): `structLendItem` leaves a method out of the type's namespace, with no error,
when the clause has no lender of that class, so the call finds no such method, and
`structLendNameOf` picks the lender again where the receiver is rewritten and where a
vtable slot's path is recorded. `String` names `view` alone; `List` names all three.
`each`/`parallel each` still read the first lender (`structLentVia`) and choose
`viewMut`/`viewUni` themselves by the written permission.

**Entries are aliases, as a sibling's are.** `structLendItem` binds each
admitted name to the body's declaration and enters the alias in the type's
namespace, so a lookup finds `AliasDclTag` and a call is the direct call of the
body's method: nothing is copied per lending type (`struct_use_lend`,
`a-folded-method-is-not-cloned-per-lending-type`). The star clause admits what
`FoldAdmitMembers` does, so a field of the body would be admitted, and
`structLendItem` refuses it: only a method, an overload set or a macro method
folds (`ErrorLend`), since a field is not reached through a borrow of the
whole. A name missing from the body is `ErrorNoMbr`, a private one
`ErrorNotPublic`, `final` and `clone` `ErrorBadFold`, and a name the type
already has `ErrorDupName`, with `as` or `but` to settle it.

**The receiver is shifted by calling the lender.** `structFoldReceiver` first asks
`structLendUseOf` whether a lend admits the name; if so `structLendReceiver`
rewrites the receiver `x` into the call `x.view()`, lowered by
`fnCallLowerMethod` (the receiver is checked already, and checking it again
fails on a node that is not idempotent, `Greeting(..)` among them). Selection
then goes on against a `&str` receiver, so a value, a borrow, a `Uni[T]` and an
`Rc[T]` of the lending type all arrive, each by the receiver coercion a method
call always has. The call's returned borrow keeps the receiver loaned, as any
method's does. A vtable slot satisfied by a lent method is filled by a thunk
that calls the lending method on the erased receiver and then the body's method
on the borrow it gives (`structMapVtableImpl` records the lending method as the
slot's path, where a field fold records fields; `genlVtableThunk`). The body's
method must be a function that exists, so an `inline` one fills no slot and the
type is not an implementer.

**Three places in the call lowering know a lend,** all through `fnCallTextOf`,
which answers whether a type is `str` or lends it, through any references:
`==` and the orderings between two kinds of text replace a lending operand by its
view (`fnCallLentOperands`, before the dispatch), so `String == Uni[str]` is
`str`'s `==` on two borrows whichever side is which; a borrowed range `&x[a..<b]`
of such a type is the call of `slice`, `sliceFrom` or `sliceThrough`
(`fnCallLowerStrRange`, which drops the borrow the parser put around the
receiver; fncall.md says how a temporary it hid is taken); and a literal wanted as a struct that declares a
static `fromLiteral(&str)` is the call of it (`slitFromLiteralFn`, in
`slitMatches` and `slitCoerce`), or, wanted as a read-only borrow of the struct,
the borrow of a temporary of it (`slitBorrowCoerce`; literals.md).

**`str` itself is declared in core.** Its struct is the compiler's own
(`strTypeDcl`, made in `stdlibInit` with its `Immutable` marker); core's source
declares `pub struct @opaque str { ... }` with its methods, and `stdlibAdoptStr`
makes the parser use the compiler's node for that declaration, once, instead of
a second struct of the name. The generator's self-check parses core's include
file again beside the program, and there `modAddNamedNode` lets that second
declaration hide the compiler's. Every method is `inline`, so none is emitted
unless called, and none instantiates a generic (a `str` method that compared
slices would put `mem.sliceEq[u8]` into every compile that loads core).
`Array[T]` is declared in core the same way (`stdlibAdoptArray`, the compiler's
`Array` struct that names the array type), as a generic; its methods are not
`inline`, since a type that folds one must fill a trait's slot with it, and a
generic instance is emitted by the program that makes it, so core still defines
nothing.

**`cstr` is declared the same way, and has a field.** `cstr` is C's `const char *`
(a one-field struct holding a `*u8`, which crosses to C as one pointer: `genlCAbiPassOne` makes a struct of 8 bytes one
integer on Win64, on SysV x86-64 one INTEGER eightbyte, a `ptr`, and on arm64 Apple an `i64`), and the C-named modules, which get no prelude and
cannot import core (core imports libc), declare their strings with it. So the compiler
makes the struct whole in `stdlibInit` (`cstrTypeDcl`, name resolved, type checked on
first use, with the field `p`) and binds the name for every module as it does
`str`. Core's source declares `pub struct cstr { p: *u8; ... }` with its methods
(`fromPtr`, `fromLiteral`, `fromOwned`, `ptr`, `len`, `view`), and `stdlibAdoptCStr`
hands the parser the compiler's node, emptied, for that declaration: a compile
with core gets core's field and methods, one without (libc's own) the
compiler's field. A literal converts to it through `fromLiteral` (`slitFromLiteralFn`),
so the hook is not special to it; the one case `slitCoerce` adds for the struct is
the refusal of a literal holding a NUL (`slitCStrCheck`, `ErrorCStrNul`).
An owner of text reaches C by `s.cstr()`, a method of `str` declared `self
&Uni[str]` (a borrow of an owner of the type, which `fnDclTypeCheck` allows as a
`self`; [fncall](fncall.md), "The borrow retry", is how a `Uni[str]` receiver finds
it, and a `&str` finds nothing) that calls `fromOwned`. A type that folds in
`str`'s methods and declares a `cstr` of its own leaves the fold's out
(`use str via view but cstr, ...`, as `String` does).
`cstr` is not a keyword, so a type may declare a method of that name
(collections' `String.cstr`, core's `str.cstr`), which hides the type inside that declaration:
collections spells the type there through an alias.

## An enum extending an enum

`extends` on an enum names the enum whose variants this one copies into its set. The
language is in [mod-extensibility](../../../../doc/manual/mod-extensibility.html#enum-extends), "Extending an enum: more variants";
this is the mechanism, in `structEnumSeedVariants`, `structEnumCopyVariant`
and what reaches the copies.

**Each base variant is copied the way a generic template is instantiated.** At the
extension's name resolution (step 4c above) each of the base's variants is demanded
resolved and then cloned (`cloneNode`, as `genericInstantiate` clones a resolved
template), with `Self` inside the copy meaning the copy. So every name inside it
stays bound to what it named in the base's scope, and nothing is resolved again in
the wrong module. The copy is then made the extension's:

- its `basetrait` names the extension, which is what its membership, its type check
  and its layout follow;
- the base in its `traits` list becomes the extension, so it answers the
  requirements the extension inherited from the base;
- its `SameSize` flag is the extension's, so it is padded or not as the extension
  says;
- its owner is the extension (`dclInfoJoin`), so its methods' symbols are spelled
  after the extension and never collide with the base's;
- it is bound in the extension's namespace. An added variant of the same name is
  `ErrorDupName`, at the added one.

The copies go first in `derived` and in the base's order, and the extension's own
variants are numbered on from the base's last value, so **every copy has its
original's tag value by construction**. The base stands as a placeholder at
position 0, so the field walk gives the extension its base's discriminant and common
fields.

**A generic enum may stand on either side of the clause.** A generic base is written
with its arguments — `extends Option[i32]`, or `extends Option[T]` from an enum
passing its own parameter on — and what is copied is then the base's variant
*template* (`Some`, a name-resolved `StructNode` with its own `genericinfo`, built
by `parseAddVariant`), cloned with the base's parameters substituted by those
arguments: the substitution `genericInstantiate` performs, through
`clonePushState(parms, args)`. Two passes, because substitution hooks a
parameter's **name** to its argument, and an argument may name one of the
extension's parameters spelled like the base's (`Pending[T] extends Option[T]`,
or crosswise, `Flip[T, E] extends Result[E, T]`). In one pass the `T` inside the
argument would be taken for the base's `T` and substituted again, without end. The
first pass renames the base's parameters to stand-ins (`-extends-T`, which no source
can spell); the second puts the arguments in their place.

- **A generic extension's copy is a generic template of the extension**, made as
  `parseAddVariant` makes a variant of a generic enum: `genericinfo` for the
  extension's parameters, and a `basetrait` written `Pending[T]`. An instance
  `Pending[i32]` instantiates the enum and every variant in its `derived` list,
  copies included, through `genericMemoize`'s tagged path — the path every generic
  enum's variants take. Nothing new instantiates.
- **An extension that is not generic, of an instance** (`IntOrWait extends
  Option[i32]`), gets ordinary variants: the arguments are concrete, so the copy is
  the instantiation, made at name resolution.
- **Either way the base is an instance**, which exists only at type check. So its
  placeholder is left standing at name resolution, as a generic variant's enum is
  (`structNameResTrait` answers NULL for an instantiation), and holds its own clone
  of the written instantiation; type check replaces `extendsbase` with the instance
  and expands the placeholder. The copies inherit the same: each splices the
  extension's fields in at its own type check.
- **A generic extension of an enum that is not generic** (`Labeled[T] extends
  Shape`) copies variants that already hold their enum's fields, spliced at their
  own name resolution, and records the extension's template in `traits` where the
  base was. So an instance of such a copy is not given the fields a second time:
  `structTypeCheck` takes a recorded template of the generic its `basetrait` names
  as already taken in, and replaces it with the instance.
- The base's own layout is untouched: its instances' `derived` lists hold only its
  own variants, so `Option[&i32]` is still a bare pointer beside a tagged
  `Pending[&i32]`.

The arguments must be written, as many as the base has parameters, and each a type
or one of the extension's parameters: `extends Option` has nothing to put in
`Option`'s `T`'s place. A count that does not match is `ErrorArgCount`, at the
clause, and an argument that is no type is `ErrorNotType`.

**A copy is no module's node.** Like a generic instance it is reached through what
made it: `structEnumCopyCount` says how many of the extension's `derived` list are
copies — those whose `instnode` is the extension, which is also what answers none
for a generic extension's *instance*, whose copies' instances are reached through
their templates' `memonodes` like every other instance. The extension's layout lays
the copies out with its own variants (step 8a of the type check sequence above; a
generic extension's are templates and are never reached), and their members are
checked from the members queue like any variant's, once no layout is in flight — so
a copy's method body that builds an added variant by value finds it finished,
however the extension was first reached. Generation reaches them from the extension
(`genlGlobalSyms`, `genlGlobalImpl`, ahead of a generic's early return, since a
generic extension's copies are how their instances are reached).

**Anything that needs an extension's variants before its name resolution demands
it** (`structEnumDemandSet`): a module's `use RichColors;` in the fold pass, which
then folds the copies with the added variants, and a path `RichColors.Red` in
`fnCallNameResPath` — asked only for a name the namespace does not have yet, since an
added variant is bound at parse. A path can be resolved in the middle of a function
body, so the demand clears the body's block scope and hooks the extension's module
over it. ⚠ **A base variant's body may not name the extension's copies**: the copies
exist only once the base variants are resolved, so that is a cycle, reported as
`ErrorCircular`.

**The two enums are two types, and nothing substitutes between them.** It has to be
enforced, because the discriminant is one shared node and the common fields are
clones: `structMatches`'s structural test would say yes in *both* directions and a
virtual reference's mapping would find every slot. Two `EnumType` declarations never
match, in `structMatches` ahead of the trait test and in `structVirtRefMatches` ahead
of the mapping. The extension's base therefore lives in `extendsbase` and never in
`basetrait`, and `extendsdcl` stays NULL: those are what the substitution walks read.

**Membership is one enum per variant.** A variant is a value of the enum its
`basetrait` names and of nothing else, and `structMatches` asks exactly that of an
enum, padded or not, before any structural test: `Colors.Red` is not a `RichColors`,
and the copy `RichColors.Red` is not a `Colors`. Two variants of one set infer that
set as their type in common by the ordinary rule, since a copy and an added variant
name the same enum.

▸ **What the refusals buy is the exhaustive match.** A base-typed value can only hold
one of the base's own variants, so a match naming those is exhaustive with no `else`.

**An extension's own methods reach every variant of its set, its copies included.**
A method with a body declared on the extension is a default of the extension, as a
base's is of the base, so each of its variants has its own clone, with `Self` the
variant; the base's variants never see it, and neither does the base. The variants
it adds get it the ordinary way, from their enum's placeholder (`structInheritTrait`).
The copies need it given, and when depends on how the copy was made:

- **Over a base that is not generic**, a copy arrives resolved with its enum's
  members already spliced, and its `traits` names the extension, so nothing would
  splice the extension's in. `structEnumCloneOwnMethods` clones them in at the end
  of the extension's name resolution, once its own methods are resolved, under a
  clone state whose `Self` is the copy. That holds for a generic extension of such
  a base too (`Tagged[T] extends Shape`): its copies are templates, and an instance
  of one clones what it holds, so the method's `T` is substituted by name like the
  rest of the copy.
- **Over a generic base**, a copy is made from the base's variant template, which
  was never spliced, so it is spliced at its own type check from the extension —
  or the extension's instance — that its `basetrait` names, and the extension's
  methods come with the base's, as they do for an added variant. Nothing new.

A name the copy already answers is left to it, as a variant's own method wins over
its enum's default: a base's variant may have declared the name itself, and keeps
its own in every copy of it. Called through a reference to the extension, the
variant's clone runs, selected by the tag, exactly as for a base's method. **That
the clone is in every copy is what keeps the vtable whole**: `structMakeVtable`
gives every public method of the extension a slot and prewires one implementation
per variant, in tag order, and `structAddVtableImpl` adds nothing for a variant that
lacks the method, which would shift every later variant's vtable onto the wrong
tag. A static function and a static stay the extension's own, as a base's do: named
bare inside its braces and qualified from outside, and never cloned.

**Inside an extension's braces its bases' names are bare too**, down the whole
chain — their static functions, statics and methods, generic or not — exactly as
its own are, in its own methods and static functions and in the variants it adds
(`structEnumHookBaseNames`, steps 2 and 9a). That is the rule for everything written
inside an enum's braces, and it is the rule for `mod A extends B`, whose `A` has
`B`'s declarations as its own names; an extension already reads its base's private
names. A name the extension holds itself is the nearer one and wins: a copy of a
base's variant, a clone of a base's method, a variant it adds, and a variant's own
member or local. It cannot redeclare a base's name (`ErrorExtendsOverride`), so
that is all a clash can be. Its copies of the base's variants keep what they bound
in the base's braces, which are the same names. What each kind of name binds to:

- **A base that is not generic** gives what it declares directly: its methods are
  already the extension's, as clones spliced in at step 8, and its statics and
  static functions are bound to the base's own, which have symbols.
- **A generic base** has members only per instance, and the instance the extension
  stands on exists only at type check, so a bare name is bound at name resolution
  to the base template's member. Type check points it at the instance's before
  anything reads it (`nameUseBaseInstanceMember`, `structEnumBaseInstanceMember`):
  from the type whose function is being checked — the extension, its instance, a
  variant it adds or a copy — up the resolved `extendsbase` chain to the instance
  listed in the template's `memonodes`, and the member of that name there. A static or a
  static function is then called as the instance's; a method or a field is lowered
  to `self.name`, by name, as the extension's own are, so `self` is this variant
  and the method its own clone. The same happens to an overload name, in
  `fnCallTypeCheck` before the set is selected from. A **qualified** name is not
  re-pointed: `Crate2.make()` still asks for the template's member and is still
  refused (`nameUseTemplateMember`).

**A name the base has is not declared again** (`structEnumOwnNamesFresh`,
`ErrorExtendsOverride`, at step 4c, before the copies are made): not a method's —
whether redeclared or overloaded — and not a variant's, a static's or a static
function's, nor the `==` every enum is given. The copies answer each such name the
base's way, so a second declaration would give it two meanings in one set. The
check walks the whole chain rather than the base's namespace alone, because a
generic base holds what it inherits from its own generic base only per instance.

**Privacy runs up the chain, not across it.** An extension is inside its base's
privacy boundary (Principles), so `structEnumSeesPrivate` walks from the enum that
owns the code being checked down `structEnumBaseDcl` looking for the enum the
receiver's type belongs to. A copy's clone of a base variant's method is owned by
the copy, whose enum is the extension, so it reaches what the extension's own code
reaches — the base's variants' privates included. So does the extension's own code:
its method's clone in a copy is owned by the copy, and its static function by the
extension. The walk matters only across modules, since code in the receiver's
module sees its privates anyway (`structSeesPrivate`). It never goes the other way,
so from another module the base does not reach an added variant's privates, and
two extensions of one base do not reach each other's: the sibling rule an
enrichment keeps (Name folding) holds here too. enum_privacy runs the reach;
module_privacy_typecheck pins an extension in another module reaching its base's.

**What an extension may not do**, all `ErrorEnumExtends` unless named otherwise:
declare a requirement, since a copy has no body to satisfy it in; declare a common
field, since it would move what the copies' methods read; declare a macro, which
reaches no copy; write an `is`, since its base's comes along with the copies and a
new requirement could not be satisfied by them; declare a name its base has, down the chain
(`ErrorExtendsOverride`); declare a discriminant or the integer type one is laid out
in; extend anything but an
enum, or itself; name a generic base without its arguments, or with the wrong number
(`ErrorArgCount`); pin a value the set already holds (`ErrorDupTag`) or one too wide
for the shared discriminant (`ErrorTagWidth`); or add a variant named as a copy is
(`ErrorDupName`). ⚠ **For a generic extension a tag too wide goes unreported**, as
it does for every generic enum: an instance is type checked before `genericMemoize`
fills its `derived` list, so `structSetTagWidth` finds no variant to measure, and a
pinned value past the discriminant's width is truncated where it is stored.

**A chain — an extension of an extension — needs no mechanism of its own.** It
works by the same demand: the middle enum makes its copies while it is resolved,
and they are what the outer one copies, so every copy keeps the tag value it was
declared with and the whole chain shares the bottom enum's discriminant. A method
the middle declares comes along the same way: its copies and the variants it adds
have it by the time the outer enum copies them. It is claimed language
(mod-extensibility.html#enumchain, "Extending an extension"), plain and generic, and enum_extends pins
it. The outer enum sees every level's names bare: the chain is walked for them.

## Flow

Flow does little with a struct as such. The one mechanism that matters:
`flowScopeDealias` asks `itypeGetDropFnDcl` for any non-reference variable
leaving scope that was initialized, not moved out and not the scope's own
result, and appends a synthesized `dropfn(&uni var)` call to the block's dealias
list. A variable that was only declared, or whose value now lives in another
variable, gets no call: the drop fn would run over storage that holds no value
of the type. Neither does one the scope hands back, which the caller receives
and finalizes. **That is the entire mechanism by which a struct on the stack is
destroyed.** One held by a region is destroyed by generation instead, which
calls the same drop at the value's death, before its memory is freed
(`genlRegionDeath`, [Generation](../phases/generation.md), "The allocation
header"), and so does a holder's drop for a struct held in its field.

Per-field release is not flow's — it is the generated drop's, at generation
(`genlStructDrop`), walking `fields` by `index`. It resolves each field's
declared type with `itypeGetTypeDcl` before asking which region owns it: a
field's `vtype` is the name it was written with, so an alias of an owning
reference stands there as a `NameUseNode` and matches no region read raw.

**An enum is destroyed the same way, through its own drop** (type check, step
8a): a value typed as the enum gets the call, and the drop runs the variant's,
which releases what the variant's fields own. Two consequences are flow's. A
copy of a value whose death releases a counted reference — a struct holding one
in a field, an enum in a variant's, however deep — adds a holder to it
([Flow](../phases/flow.md), "The count counts holders"), or each copy's drop
would release the one owner again. And a match's binding is the matched value
under its variant's name, so it owns nothing and the matched value is what the
scope releases (Flow, "A match's binding is the matched value").

Flow's gate asks whether each local's type carries a borrow
([Flow](../phases/flow.md), "The gate"), which for a struct means its fields and,
for an enum, its variants. The answer is remembered in `carriesborrow`, because
asked afresh at every variable it cost flow 10–20%. Whether a value of the type
needs tracing (`itypeHoldsTraced`: its fields, an enum's variants, and what a
type declaring `GcTraceElements` gives references to, through owning references of regions
that are not traced and stopping at every other reference and pointer) is
remembered the same way, in `holdstraced`, and whether it cannot be traced
(`itypeCannotTrace`, in `cannottrace`) and holds a reference into a traced
region with a write barrier (`itypeHoldsBarriered`, in `holdsbarrier`) by the
same walk, since the type record, the trace, and the placement rules of traced
references all ask them ([What a region is](module.md)). A struct reached again
through an owner while it is asked ('next Rc[Node]') answers no where it was
first asked, and the answers that waited on it are settled there. Whether
it holds an atomic value inline (`itypeHoldsAtomic`: a struct declaring
`AtomicValue`, or its fields and an enum's variants, stopping at every
reference and pointer) is remembered in `holdsatomic` by the same walk
(`itypeStructHolds`), asked of every global and every `const`.

## Generation

Three shapes, the first two chosen in `genlSetupTaggedTrait`:

- **Nullable pointer** — a `SameSize` enum with exactly two variants, one of
  one field and one of two whose second is pointer-like. **No struct is emitted
  at all**; the value *is* the pointer and null is the empty variant (for a
  slice or a virtual reference, the null pointer word of the pair; a slice's
  pointer word is therefore never null, even for an empty slice, which
  `sliceFromParts` makes a dangling aligned address when given a null one). Each enum
  decides it for its own set, so an `Option`-shaped base keeps it whatever extends
  it: the extension's copies are other declarations, and with a third variant the
  extension is tagged.
- **Same size** — every variant re-emitted with `[N x i8]` trailing padding to
  the largest, rounded up to the strictest variant alignment; the enum's body is
  its own fields (tag and common fields) and then its payload to that size, never
  a copy of one variant's layout, whose padding a first-class load or store would
  drop along with any other variant's field that sits in it. The payload is a
  scalar (`genlEnumPayload`) wherever every variant with anything in those bytes
  has the same integer, float or pointer there, and bytes elsewhere, so that
  `Option[i64]` travels as one `i64` and not as fifteen bytes.
  Measured: `%Circle = { i8, i32, i32, [4 x i8] }` beside
  `%Rect = { i8, i32, i32, i32 }` and `%Shape = { i8, i32, i32, i32 }`;
  `Option[i64]` is `{ i8, [7 x i8], i64 }`.
- **Unpadded** — each variant emitted at its own size, the tag still first.
  Measured, for an `@unsized` enum of an empty variant and one holding three
  `i64`s: `%Ping = { i8, i32 }` beside `%Payload = { i8, i32, i64, i64, i64 }`.

**The discriminant's width is not generation's.** Type check settles it, because it
follows the tag values rather than the variant count and generation cannot
see a pinned value in `derived->used`. Generation writes a tag value through
`genlTagConst`, which cuts a negative value's 64 bits to the discriminant's width
first, as a literal's are.

**An enum's drop is built in each shape** (`genlEnumDrop`): a switch on the tag
in the two tagged shapes, each case the variant finalized in place through a
pointer recast to it, and a null test in the nullable-pointer one, whose one
variant's reference is the value itself. [Generation](../phases/generation.md),
"The allocation header", is the rest.

**Every variant is in one enum's list**, an extension's copies being declarations of
their own, so the memoized `llvmtype` slot is set once, by its own enum
(`genlSameSizeTrait`), and each set is padded to its own largest. The copies' named
structs share their originals' spelling, which LLVM numbers apart (`%Circle`,
`%Circle.26`).

**The tag selects a variant's vtable two ways, and which one is a property of the
tag values.** `structMakeVtable` prewires the vtable list in `derived` order, so
where every variant's tag value *is* its position the tag indexes the list
directly, which is one load (`genlTagsIndexVtables`). A pinned value breaks that —
`Red = 0xFF0000` would index four million entries past the end — so the sparse case
compares instead, one `select` per variant with the last as the fall-through
(`genlVtableForTag`). That costs code at the coercion rather than a table
proportional to the largest value, and it needs no basic blocks, so nothing depends
on where the coercion sits.

**A reference to an enum converts to a virtual reference to another trait the
same way, always by comparison.** What `&Shape` points at is a variant, so the fat
pointer must carry that variant's vtable for the other trait, and no vtable is
built for the enum itself: its slots would name the enum's methods, none of which
is generated, and before 25 Sept 2026 that is what linked as an unresolved symbol.
`structVirtRefMatches` asks the enum to comply as any type does, keeps nothing
from that mapping, and registers every variant instead; the conversion then picks
the variant's by the tag. The other trait's vtable list is in the order conversions
registered its implementers, not in tag order, so the tag never indexes it
(`genlConvert` indexes only when the source is the enum's own vtable). An open
trait has no tag to pick with, so a plain reference to one converts to no other
trait. `trait_enum_vref` runs it, and `trait_typecheck_enum_vref` pins the
refusals. A trait pattern in a match on an enum ([cast](cast.md), "Trait patterns")
makes the same conversion for the variants that comply alone: the enum need not comply,
each variant that does is registered (`structVirtRefMatches` on the variant), and the
selection by comparison skips the others.

**Generation consumes without validating**: `FieldDclNode.index` for every GEP
and `extractvalue`, and `vtblidx` for vtable slots.

## Hazards

- **`&<Struct` is refused**: `refvirtTypeCheck` requires a `TraitType`. The
  language question of whether it should work was closed on 1 Nov 2026.
- **An `is` list refuses an enum at every position, and the check is by name**:
  `structRefuseClosedIs` asks only placeholders named `_`, since the base
  placeholders name resolution inserts carry the base's name and are the one
  legitimate way an enum's fields reach a type. A new kind of placeholder must keep
  that distinction, or an enum in a list will splice its tag in again — which is
  what `is Named, Left` and `mixin Left` both did until 25 Sep 2026, a second
  discriminant being caught only by type check's one-discriminant rule, since
  `namespaceAdd` silently ignores `_`.
- **A member taken from an `extends` base, or folded from a sibling, cannot be
  named bare where either side is a generic.** Both are taken in type check
  there, after every body has been resolved, so `self.name` is how such a member
  is reached inside the folding type's own methods. Where both are plain
  declarations there is no such limit, and `struct_extends` and
  `struct_use_sibling` name everything bare.
- **A default method cloned from an instance of a generic trait, or a member
  folded from a field whose type is a generic's parameter, cannot be named bare.**
  The instance exists only when type check instantiates it, so what it contributes
  joins the type's dictionary after every body has been resolved; such a name is
  reached as `self.name`. A trait or field type that is a declaration when the type
  is resolved has no such limit. **Only cloned defaults are affected** — a trait
  contributes no fields, so a field of a generic trait is a requirement the type
  declared for itself and is an ordinary member of it.
- **A method that has been type checked is no longer fit to copy.** Type check
  lowers a body in place — a bare method call is given its receiver — so a copy
  of a checked body, checked again as another type's method, is lowered twice and
  refused (`ErrorNoCandidate` on the doubled receiver). Name resolution copies
  before any type check begins, so it never meets this. An enrichment taken in
  type check does, because its base was checked first, which is why a type sets
  its `final` and `clone` aside unlowered in `lifecycle` as its layout settles
  (`structKeepLifecycle`) and an enrichment taken after that copies those
  (`structEnrichLifecycle`). `struct_extends_lifecycle` pins both generic
  shapes with a finalizer that calls a method bare.
- **A finalizer an enrichment adds runs only while the value is typed as the
  enrichment, so a by-value conversion that would skip it is refused
  (`ErrorEnrichFinalSkipped`).** Where the base declares no `final`, the enrichment
  may declare one, and it is this type's drop and not the base's. A value that
  crosses to the base's name by value is dropped as the base — so
  `let p: Plain = PlainFin(1)`, or passing a `PlainFin` to a parameter typed
  `Plain`, ran no finalizer at all (measured on master before the rule). Ruled
  (design chat, 1 Nov): refuse the copy, move or owning handoff of a value whose
  type has a `final` into a type that has none, naming the enrichment; a borrowed
  reference is unaffected, since the owner keeps its type and its drop. It is made in
  `iexpCoerceShape`'s `CastSubtype` arm, which every by-value path reaches (an
  initialiser, an assignment, an argument, a return, a constructor's field, a move),
  by `structEnrichFinalSkipped`: the two types are an enrichment and its base (or
  siblings, or down a chain), the source's namespace has `final` and the target's
  has none. An owning reference (`Uni`, `Rc`, an owning array reference) of the one
  converted to the same of the other is answered through its pointee. Pinned in
  `struct_typecheck_extends_final`, with what is not refused in
  `struct_extends_final_borrow`. Two siblings that each declare a *different*
  `final` are refused too: a type's `final` has an origin (the top of its `extends`
  chain that has one, `structFinalOrigin`), and a conversion between types of
  different origins skips the source's. Types of one origin (two enrichments of one
  enrichment) carry copies of one `final` and convert freely. An array by value is
  answered through its element type. A type that merely holds an enrichment inside a
  generic (`Option[PlainFin]`) is no conversion of the pointee, and is refused as a
  different type (`ErrorInvType`). A base's own `final`
  has no such gap, since every enrichment carries a copy.
- **A folded copy is a snapshot until the folding type is laid out.** It takes
  its origin's type node and index at expansion, in name resolution; if the
  origin's type is an instantiation of a generic, type check replaces that node
  in the origin and the copy is refreshed only when this type's field walk ends
  (`structFoldRefresh`). Nothing reads a copy's type before then except through
  a cycle of references between two folding types, where the refresh demands
  the origin field's own check and reads it, whatever its type's check has got to.
- **The demanding type's generic parameters stay hooked while a trait is
  resolved by demand.** A name the trait fails to declare that happens to spell
  one of them binds to it silently, where it would otherwise be `ErrorUnkName`.
  Only a program already in error can meet it.
- **An enum's `TypeChecked` does not mean it has a size.** Its size is computed at
  generation from `derived`, and while one of its variants is being laid out it
  has none. `itypeVariantPending` exists for exactly this. No member meets that
  window, since members wait until every layout is done; only a layout does — a
  real cycle through the variant, or a reference in the variant's layout whose
  target holds the enum by value (see [Type Check](../phases/type-check.md),
  "Layout before members").
- **An enum's method is never generated for the enum, unless its receiver names
  it.** Each variant has a clone, and a call through a reference to the enum
  dispatches on the tag. A call on a value typed as the enum for a reference
  `self` borrows the value and dispatches through the borrow the same way
  (`fnCallLowerMethod` hands it to `fnCallLowerTraitMethod`). For a by-value
  `self` it would need the same dispatch on a value, which is not built, so
  `fnCallLowerMethod` refuses it with `ErrorEnumValueDispatch` rather than leave a
  call to a function that does not exist. The same absence is why a
  virtual reference to another trait is built from the variant's vtable and never
  from one for the enum. **The exception is a method whose written receiver names
  the enum** (`self: &Lamp`, `&mut Lamp`, `self: Lamp`; `structIsWholeEnumMethod`,
  read off the parameter as written, so `Self` and an omitted type are the
  variant's): it is one function over the whole enum. `structInheritTrait` and
  `structEnumCloneOwnMethods` do not clone it, `structMakeVtable` gives it no slot,
  `structCheckTraitReqs` does not count it a requirement, `fnDclTypeCheck` checks
  its body with the enum as `self` (where `match self` and `self is Red` work),
  `genlGlobalSyms`/`genlGlobalImpl` generate it, an include file declares it
  `extern` (the parser allows `extern` in an enum for exactly this receiver,
  `parseNamesEnumReceiver`), and a call is not refused or dispatched by tag
  (`fnCallLowerTraitMethod`, the `ErrorEnumValueDispatch` test). A value of a
  variant reaches it by `fnCallLowerMethodOn` finding it in the variant's enum
  when the variant has no method of that name, the receiver widened to the enum by
  the ordinary candidate test, so a variant's own method of the same name is the
  one a variant-typed value calls. A generic enum's receiver is a call,
  `self: &Box[T]`, until the signature is checked, and a use of the instance after:
  `structIsWholeEnumMethod` reads the call by the generic it names
  (`structNamesGenericEnum`: the owner, or the generic the owner is an instance
  of, `genericTypeTemplate`), and a checked use naming another instance of the
  same generic as whole-enum too, so the answer does not change between the
  variants' copies being made and the body being checked; `fnDclTypeCheck` then
  refuses a receiver naming another instance (`ErrorInvType`). A generic method
  (`map[U]`) is read the same way: its own type parameters do not change what its
  receiver names, so it is not copied into the variants, and a variant's value
  reaches it in the enum. In an include file a non-generic enum's whole-enum
  method is cut to `extern` (one function, the package's object defines it), but
  a generic enum's goes in whole (`incMemberFnCarried`, incfile.c): each object
  that uses an instance defines it, so an importer's instance needs the body
  (test `module_build_generic_enum`).
  **A by-value receiver that names no enum is the other half**
  (`structTakesSelfByValue`: a method with a body whose `self` is not a reference;
  one naming the enum is whole-enum above): each variant's clone has its own
  `Self` for the receiver, a parameter and the result, so
  `setN(var self, v: i32) Self` is `setN(var self: A, v: i32) A` in `A`.
  The enum's own copy says `Self` = the enum, and nothing dispatches it (the call
  on an enum value is refused above), so the copy itself is no requirement:
  `structMakeVtable` gives it no slot. A variant that declares its OWN method of
  the name replaces the clone, and `structCheckTraitReqs` holds it to the enum's
  signature with `Self` read as that variant (`selftype` = the variant, not NULL),
  so a different parameter or result is `ErrorInvType` naming the signature
  (`structSpellByValueSig`). It is held because by-value dispatch on an enum value
  is not built yet, not ruled out: when it is, every variant's method of the name
  must satisfy the enum's. In the enum's own method `Self` is bound to the enum, so
  `fnSigReqTypeSame` never takes the enum for it (`fnSigReqNamesEnumSelf`): a
  variant returning the enum where `Self` is wanted is a conversion and is refused.
  Without the vtable rule a variant whose clone differs in `Self` could not fill the
  slot, `structMapVtableImpl` would drop the variant from the enum's vtable list,
  and a tag index would read past it. A `self: &` copy stays a requirement and a
  slot, satisfied by exactly its signature (`selftype` NULL in `structCheckTraitReqs`).
- **`structAddField` drops a duplicate-named field from `fields`** while the
  parser has already assigned indices, so positional literals shift.
- **An enum's equality is declared even where it cannot be given.** Where a variant
  carries fields, the comparison is the tags and then the variant's own `==`, and an
  enum with a variant that carries fields and declares none cannot be compared. Its
  `==` is entered anyway, carrying `NoEqIntrinsic`, and `fnCallLowerMethod` hands
  the call to `fnCallLowerEnumEq`, which makes it a call of the enum's `-eq`
  (`structSetEnumEqFn`) or refuses it with `ErrorEnumEquality` naming the first
  variant with no `==` and what it carries — so the author is told why instead of
  reading the absence of `==` as an oversight. Nothing generates that intrinsic.
  Only the `==` is declared there: the `!=` is derived from it, as any type's is
  (`fnCallNeFromEq`), where a payload-free enum declares both. An instance of a
  generic enum is cloned without the template's `==`, which sits in the namespace
  alone, so it declares its own as it is type checked (`structTypeCheck`).

## `unionc`, a C-style union

A `StructNode` with `isunionc` set (`parsetype.c`), so name resolution and methods
are a struct's. What differs:

- `structUnioncCheck` (`struct.c`) refuses a member with cleanup or a reference and
  anything but fields and methods; `typelit.c` builds one from exactly one named
  member; `cast.c`, `destruct.c` and `fields.c` refuse `is`, a field list and `#fields`.
- Borrow checking: a member step is `PlaceStepUnion` (`flowpath.c`), so all members
  overlap.
- `trustreport.c` reports a read, borrow or compound write of a member as `union-read`.
- Generation: `genltype.c` lays it out as storage of the largest member at the
  largest alignment, `genlexpr.c` reaches every member at offset 0 and zeroes the
  rest at construction, and `genlcabi.c` classifies it for System V and arm64.

## What lives elsewhere

- Layout, size, and why `TypeChecked` sits where it does: [Type Check Phase](../phases/type-check.md), "Struct and trait"
- Enums at LLVM level, and vtables: [Generation](../phases/generation.md)
- Field declarations, and what their permissions govern: [vardcl](vardcl.md)
- Virtual references and how a vtable is selected: [references](references.md)
- Instantiating a generic struct: [generic](generic.md)
