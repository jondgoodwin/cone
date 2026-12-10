`NameUseNode` is every appearance of a name in a program. One struct, one tag,
`NameUseTag`, from the parser to generation; what the name meant is asked of the
declaration it is bound to, never stamped on the use.

**At a glance.** Built by the parser, bound to nothing. Name resolution binds
`dclnode`, and from then on `isExpNode`, `isTypeNode` and `isMetaNode` answer
for the declaration. Type check demands the declaration, reads its type, and
lowers two special cases. Flow uses it as the one place initialization and move
state are diagnosed. Generation loads.

*Provenance: read from source.*

## Shape

| Field | Meaning |
| --- | --- |
| `namesym` | the interned name — compared by pointer identity, never by string |
| `dclnode` | the declaration it names. **NULL until name resolution**, and NULL for a member name until type check selects the member |
| `vtype` | the declaration's type, taken during type check |
| `lifeuse` | on a type's use, the lifetimes it names (`LifeUse`, `ir/types/lifetime.h`), or NULL: a struct's declared ones, positionally, as the parser takes them out of its brackets (`Cursor['a]` is this name, no call); and on a generic instance's use, the type arguments as written where one holds a borrow, since one instance, made with every lifetime erased, serves uses naming different lifetimes (`lifeUseInstance`). On a use of a value, type parameter, function, global, const, module or field, name resolution refuses the lifetimes (`ErrorLifetimeArgs`) and drops them (`nameUseLifeCheck`) |

`FlagQualified` says the name was reached through a namespace — `math3d.Point3`
— rather than written bare. The path collapse in `fnCallNameRes` stamps it, and
the two lowerings that insert an implicit `self` read it: neither may fire on a
name the source qualified. *Which* namespace it came through is not kept,
because nothing asks.

`FlagPattern` marks a pattern's bare root — `Red` in `case is Red`, `Circle` in
`case let &Circle(c)`, `K` in `case K` — which is looked up in the matched value's
enum before its lexical meaning. The parser stamps it, `nameUseNameRes` leaves
such a name unbound instead of reporting it when nothing lexical answers, and
`castPatternBind` (or, for a value alone, `castMatchValueTypeCheck`) binds it at
type check and clears it. See [cast](cast.md).

One tag serves three situations, told apart by `dclnode` and by where the node
sits:

| A use that is | Has | Because |
| --- | --- | --- |
| not yet resolved | `dclnode == NULL`, and is in no group | the parser built it; name resolution has not reached it, or failed to bind it, or it is a pattern's root waiting for type check |
| resolved | `dclnode` set; answers `isExpNode`, `isTypeNode` or `isMetaNode` for the declaration | `nameUseNameRes` bound it, or a constructor built it pre-resolved |
| a member name — `.field`, `.method`, an operator | `dclnode == NULL` until `fnCallLowerMethod` selects the member; sits in a call's `methfld` | selecting a member needs the receiver's type |

**A member name is a position, not a kind of node.** It is an ordinary
`NameUseNode` that name resolution never sees — `fnCallNameRes` leaves the
call's member slot alone, and nothing else hands one to `inodeNameRes` — and
every reader that meets one is holding a call's `methfld` and knows it. The one
question it can be asked before the member is selected is `isNameUseNode`, which
tells it from the `ULitTag` a tuple index puts in the same slot. Once
`fnCallLowerMethod` has selected the member the node is usually repurposed into
the call's `objfn`, and answers as a value from then on.

**How the one tag was reached, measured** (PRs 84 and 85, 16 Sep 2026). A name
use used to be retagged at resolution into one of six destination tags, and the
group bits decided what it was. The predicates replaced them only after shadow
instrumentation compared the old mask answer with the new one at every call,
over the suite and a root compile of all 153 test files — 196,623 `isExpNode`,
298,388 `isTypeNode` and 26,177 `isMetaNode` calls, then, with the retag block
gone, 724,268 name-use predicate calls and 121,462 checks at the 30 converted
readers — with **zero disagreements**. `MbrNameUseTag` went on the same kind of
evidence: of 29,382 name uses that reached name resolution and 28,034 that
reached type check, none was a member name, and the one reader that depended on
the tag alone, the unbound-name fallback, was asked 18 times, each an unresolved
name in a reject scenario.

## Constructors

| Function | For |
| --- | --- |
| `newNameUseNode` | a parsed name |
| `newNameUseFromLex` | the same, positioned on an existing node — for anything synthesized |
| `newMemberUseNode` | a member name, for a call's `methfld` — the same node, named for what the call site is building |
| `newNameUseFromDclNode` | a **pre-resolved** use, `dclnode` already set |
| `newNameUseAndDcl` | a working variable plus a use of it, for desugaring |
| `cloneNameUseNode` | instantiation — calls `cloneDclFix` to re-point at the correspondingly cloned declaration |

## Parse

`parseNameUse` builds it from one identifier, and that is the whole production.
A path through namespaces is written with periods, parses as a chain of member
accesses, and is collapsed by `fnCallNameRes` — see [fncall](fncall.md), "Name
resolution".

**Some uses arrive already resolved.** The anonymous variables desugaring
synthesizes — `match`'s subject capture, a bound pattern's value, a lifted
closure's reference — are built with `dclnode` set. `nameUseNameRes` returns
immediately for these.

## Name resolution

`nameUseNameRes` is one pointer read and no scope walk:
`name->dclnode = name->namesym->node`. Ordering falls out of hook push order,
not from a written rule.

Every name that reaches it is a bare one. A name reached through a namespace
was bound by the path collapse, and the node it left behind arrives here with
`dclnode` already set, so the pass returns at once — the same early return the
pre-resolved desugaring synthesizes take.

That is the whole of it: `dclnode` is set and nothing else on the node changes.
A name the hooks do not answer is `ErrorUnkName`, unless it carries
`FlagPattern`: then it stays unbound and unreported, because it may be a variant
of the matched value's enum, which type check decides. Where an import of this
module renamed a module of that name with `as` (`importRenaming`), the message
says which name it is reached by instead.

**A variant's name over a module's type.** Inside an enum's braces a variant's
bare name comes before the module's, so `enum Shape { Circle(&Circle); }` holds a
reference to the variant, not to a `struct Circle`. That is no error, but the
errors that follow from meaning the struct do not say it. `nameUseShadowRecord`
keeps each such use, and a compile that fails with errors of its own ends with a
note (`nameUseShadowNotes`, called by `conec.c`) where the module's declaration of
the name is a struct, enum or trait. The note prints, once for each variant, only
when an error was reported on the use's own line or on a line that writes the
variant by its path (`Shape.Circle`). It therefore misses an error that follows
from the shadow on a line with neither, such as a missing field after
`case Circle(c)`: silence is preferred to a note beside code that compiles.

## What a use answers

`isExpNode`, `isTypeNode` and `isMetaNode` ask `nameUseGroup`, which follows
`dclnode` to the declaration at the end of the chain of names (`nameUseGetDcl`)
— through an alias too, since an alias stands for its target — and classifies
that: a variable, function, overload set, field or constant → expression; a
macro or generic parameter → meta; **everything else, including a module, →
type** by fallthrough. A use bound to nothing — unresolved, or a member name
before type check selects the member — is in no group: none of the three
answers true.

`nameUseNames(node, dcltag)` asks the sharper question a reader usually means —
does this name a `ConstDclTag`, an `FnOverloadDclTag`, a `MacroDclTag`, a
`GenVarDclTag` — and answers no for a node that is not a name use and for one
bound to nothing.

The use is asked rather than stamped because an alias has nothing to stamp: a
name that resolves to a binding pointing at a declaration is whatever the
declaration is, and only the declaration can say. The alias exists now
(`AliasDclNode`), for a method a type holds by folding, and a bare use of one
answers as the method.

Privacy is checked where the path is collapsed, not here: a declaration not
written `pub`, reached through a namespace from outside its module, is
`ErrorNotPublic`. **The declaration stays attached after that diagnostic** — it
is the one the program asked for, and leaving the use unresolved would hand the
next pass a null.

## Type check

Two entry points, because a type name and a value name want different things.

`nameUseTypeCheck` (value position), in order:

0. **A use bound to an alias is re-pointed at what the alias stands for**, so
   everything below reads a declaration's type and tag. An alias its fold
   failed to bind was reported there; the use takes `errorType`.
0a. **A use bound to an alias a *global's* fold made becomes `global.name`.**
   The alias records the global its target is reached through, so the lowering
   is `aliasDclThroughAccess` and has no receiver to find: a global is one
   instance at an address known at compile time. Unlike the bare-field lowering
   below, it fires whether or not the use was qualified — `mymod.speed` names the
   module's binding, and the binding is still reached through the global. A
   folded name being *called* never arrives here, because `fnCallTypeCheck`
   rewrites the call before it reads its callee, so what reaches this step is a
   member read.
0b. **A member of a generic type itself is refused** (`nameUseTemplateMember`):
   a function or static whose owner still carries `GenericInfo`, reached as
   `Box.stat` on a `struct Box[T]`. Only an instance's copy of it is ever
   generated, so the use has to name an instance — `ErrorArgCount`, since no type
   argument list is written where one is required. The message names the path
   that works for a function, `Box[...].make`; a static global is not reached
   through an instance yet, and its message says so. A *call* of a function that
   takes no `self` never gets here: `fnCallTypeCheck` infers the instance and
   rebinds the name first ([generic](generic.md), "A static function named
   through its generic type"). A use inside the generic's own
   body arrives here bound to the template's member only when the instance has no
   copy of it to re-point it at ([generic](generic.md), "How a cloned name gets
   re-pointed"): the member's `where` clause is unmet there, and the use is
   `ErrorWhereAbsent` instead ([generic](generic.md), "Constraints"). `fnCallLowerOverloadFn` asks the same of an overload name's
   candidates before selecting one. **Nor does a bare name inside an enum
   extension's braces that names a generic base's member**: name resolution bound
   it to the base template's, since the instance the extension stands on exists
   only at type check, and `nameUseBaseInstanceMember` first points it at that
   instance's member of the same name ([struct](struct.md), "An enum extending an
   enum"). `fnCallTypeCheck` does the same for a bare overload name before its set
   is selected from. A qualified use is left as written, and refused here.
1. **An overload name is refused here.** It names a set, not a value; only a
   call may use it, and `fnCallTypeCheck` rewrites the use to the concrete
   declaration before this is reached. `ErrorOverloadUse`.
2. **A bare field name becomes `self.field`.** This is lowering — it builds a
   call node and takes its type from what that call resolves to — so it belongs
   here rather than in name resolution, which had no type to work from. It
   synthesizes a resolved `self` from parameter 0 and re-reads the name as a
   member. Outside a method there is no receiver, so it is `ErrorUnkName`: "there
   is no self here to reach it through." `nameUseNoSelf` reports it, here and
   for a bare method in `fnCallTypeCheck`: where the member's name is also a
   module the type's module binds — the member hides it — the message names the
   two fixes, with the case's own names: import the module under another name
   (offered where an import binds it), or reach it through the module's own name.
   The type is the method's owner, or for a field, which records none,
   `pstate->typenode`. **Bare is the whole of the condition:
   `FlagQualified` excludes a field named through its type, `Gadget.w`, which
   asked for that type's field and not for this method's receiver.** A field
   named through its type has no value (a field is per instance, with no
   storage of its own), so it is `ErrorFieldViaType` and the use takes the
   error type; generation would have nothing to load.
3. **Demand the declaration.** `inodeTypeCheckAny` on `dclnode` — this is what
   puts the work in dependency order rather than source order.
4. **Circularity.** A declaration still under check whose type is *still*
   `unknownType` is a constant or an inferred declaration defined in terms of
   itself. `ErrorCircular`.
5. Take `vtype` from the declaration.

`nameUseTypeCheckType` (type position) does step 3 and nothing else. **Naming a
type that is still being laid out is not an error** — the name resolves to the
same declaration either way. What such a type cannot answer is its *size*, and
that is asked where a value of it is held, not here.

**A name that is no value is refused by its consumer, not by the name's check.** A
call's callee is a name bound to a function by design, so `nameUseTypeCheck` cannot
refuse one. What a name written bare is asked where its value is used or thrown away:
a statement (`blockStmtTypeCheck`, and a block's last line that ends in `;`) and the
value `_ =` takes (`assignSingleCheck`) ask `nameUseNoValue`, which refuses a function's
name, `f;`, `(f);`, `g;` (generic), `S.m;` (`ErrorNoSize`, the cause "a function
signature is not a value at all", as `let c = f;` is), and a type's, `S;`, `Tr;`,
`i32;`, an alias (`ErrorNotTyped`, as `let c = (S);` is), naming the type
(`iexpNotTypedMsg`, which `iexpTypeCheckAny` and a coercion of a non-expression
share). It asks that of what was
written as a bare name before the check: a function's instance, `g[i64];`,
stands as a statement. A type written any other way, `*S;`, `&S;`, `Box[i32];`,
`(i32, i32);`, is refused the same way. A type written to the left of a `<-` of
several entries, or of a repeat, fill or `each`, `Uni[Array[u8]] <- 1u8, 2u8`, is
refused by `contentsLowerEntries` (`ErrorNotTyped`, naming the form that takes
contents, or for an owner of `Array[T]` or `str` the copy of a borrow).
A function's name is no assignment target (`f = f;`,
`ErrorBadLval`, `assignTargetsTypeCheck`). An element of an untyped array literal asks
too (`[f]`, `arrayLitTypeCheckElems`). `nameUseWasName` answers 2 for a call that gives
type arguments in parentheses, `h(S);`, which type check rewrites to the instance's name:
that one is refused with its own message (type arguments are written in brackets), only
where it became a function.

## Flow

`nameuseFlow` is where initialization and move state are **diagnosed** by the
main walk — with `nameuseFlowBorrowed` beside it; the path walk diagnoses what
only a path shows (`dropRefuse`, below). `nameuseFlow` checks a name read:

- not `VarInitialized` → `ErrorMove`, "has not been initialized"
- `VarMoved` → `ErrorMove`, "value has been moved out"

`nameuseFlowBorrowed` checks the variable at the root of a borrowed place
(`borrowFlow`) the same two ways, with "There is no value to borrow": a borrow
of a variable never given a value would let a method read memory never
written, so `&c`, `&mut c`, a method's receiver and a field's borrow are all
refused until the variable holds a value.

It returns immediately for anything that is not a `VarDclTag`, so a function or
constant name passes through untouched. The flags themselves are read elsewhere
too — `assignlvalrtype` and `flowScopeDealias` both consult them.

The flags are the state along the walk in source order, the arms of an `if`
joined after it: a move in one arm of an `if` is not seen by the other, and
counts as a move after the `if` unless that arm jumped away (a `return`, or a
`break` or `continue`, whose state its loop joins where the loop ends);
"initialized on one branch" reads as
initialized after it. What the walk in source order cannot see — a loop's
earlier pass, and a variable given a value on one branch only — the path walk
refuses for a variable that moves or has anything to do as it dies, and for
any local declared without a value (a number, a borrowed reference, a raw
pointer), where it runs ([Flow Analysis](../phases/flow.md), "Drop flags").

A name use a value moves out of, or out through, carries `FlagMoveOut` or
`FlagHollowOut`, set by `flowMoveSource`: generation updates the variable's
drop flag there (`genlDropFlagUse`), whether the name is generated as a value
or as an address.

## Generation

`genlExpr` recognizes a value name (`isNameUseNode` and `isExpNode`) ahead of
its switch and loads `dclnode->llvmvar` — which is a **pointer to** the value,
since every local and parameter is an alloca. A `ConstDclTag` recurses into the
constant's value instead. `genlAddr` returns `llvmvar` itself without the load,
and for a `ConstDclTag`, which has none, the address of its value
([vardcl](vardcl.md), "Shape").

That one-level difference between `genlExpr` and `genlAddr` on the same node is
the most common way to be off by an indirection here.

## Hazards

- **`dclnode` is NULL for a member name** until the member is selected. Code
  that walks name uses and dereferences `dclnode` must not reach into a call's
  `methfld`; `nameUseNames` and the three group predicates are safe to ask.
- **`dclnode` may be NULL after name resolution for a pattern's root**
  (`FlagPattern`) until its `is` test is type checked. Only the pattern's own
  nodes hold it, and `castPatternPending` is the question to ask before reading
  its type.
- **A use of a module's name answers `isTypeNode` true.** `ModuleTag` is in
  the statement group, so `isTypeNode` is false for the module itself; the use's
  answer is `nameUseGroup`'s fallthrough for every declaration that is not a
  value, a macro or a generic parameter, not a claim that a module is a type.
- **Names are compared by pointer**, never by string. A name built without
  `nametblFind` will never match anything.
- **`newNameUseNode` takes the lexer's current position.** For a synthesized
  use, use `newNameUseFromLex` or copy the position, or the diagnostic points at
  end of file.
- **The overload refusal and the bare-field lowering both run before the
  declaration is demanded.** Anything inserted into `nameUseTypeCheck` has to
  decide which side of that it belongs on.
- **A cloned use needs `cloneDclFix`**, or it points at the template's
  declaration instead of the instance's. That includes a generic type's own
  bare name inside its braces, which is the instance being defined: the clone
  maps the template to its reserved instance ([generic](generic.md), "A generic
  type's own name is in the map too").

## What lives elsewhere

- Hooking, lookup order, and what the pass does retag: [Name Resolution](../phases/name-resolution.md)
- What a name *means* — visibility, imports, overloading: [Names and Namespaces](../../../../doc/design/names-and-namespaces.md)
- Demand, circularity, and the two marks: [Type Check Phase](../phases/type-check.md)
- Why an overload name has no value: [IR Nodes](_index.md), "FnOverloadDcl"
- The disjoint case, a bare *method* name being called: [fncall](fncall.md)
