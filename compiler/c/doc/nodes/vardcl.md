Three declaration nodes that look alike and are not: `VarDclNode` (globals,
locals, parameters, and compiler-injected temporaries), `FieldDclNode`, and
`ConstDclNode`. They differ mostly in **what they do not have**.

**At a glance.** Built by `parseVarDcl`, `parseFieldDcl`, `parseConstDcl` —
each with a different set of what is allowed, though the first two now share one
declaration-word rule in `parseDclWord`: `let` or `var`, defaulting to `let` on a
variable and `var` on a field. A constant has no permission at all. Name resolution hooks a local
*after* resolving its initializer. Type check runs permission → type →
initializer → literal rule → size rule. Flow registers the variable, moves or
copies the initializer, and marks it initialized. Generation allocas.

*Provenance: read from source; the `undef` behavior was measured.*

## Shape

| Field | `VarDclNode` | `FieldDclNode` | `ConstDclNode` |
| --- | --- | --- | --- |
| `vtype` | declared or inferred | declared or inferred | declared or inferred |
| `namesym` | yes | yes | yes |
| `value` | initializer, or NULL | default, or NULL | **required** |
| `perm` | yes | yes — governs writes, see Hazards | **none** |
| `scope` | 0 global, 1 parameter, 2+ local | none | none |
| `index` | parameter position | **LLVM struct field slot** | none |
| `vtblidx` | none | vtable slot | none |
| `fold` | none | the field's `use` clause, or NULL — [struct](struct.md), "Name folding" | none |
| `hop` | none | on a **folded copy**, the field of the same type it is reached through; NULL on a declared field | none |
| `dclinfo` | owner and the facts the linker symbol is spelled from, globals only — [Names and Namespaces](../../../../doc/design/names-and-namespaces.md), "Symbols" | none | none |
| `llvmvar` | alloca or global | none | **none** |
| `flowtempflags` | `VarInitialized`, `VarMoved`, `VarHollow`, `VarDropFlag` | none | none |
| `flowdepth` | the conditional depth it was declared at, for the drop gate ([Flow Analysis](../phases/flow.md), "Drop flags") | none | none |
| `hollowed` | on a local owning reference, each move that took what it points at out ([Flow Analysis](../phases/flow.md), "A move out through a sole owner"); `hollowall`, every such move in the function, on any path, with `hollowuse` the use of the variable's name each is reached through, in the same order (the path walk says which of them reach a release) | none | none |
| `llvmflag` | its drop flag's `i8` slot, for a variable with `VarDropFlag` | none | none |
| `flowflags` | **dead** — zeroed twice, never read | none | none |
| `userlocal`, `nuses`, `nwrites` | `userlocal`: the parser set it on a `let` or `var` the reader wrote as a block statement (not a pattern's or a macro's binding); `nuses` counts name uses type check saw, `nwrites` those that were the target of a plain `=`; `blockTypeCheckIn` warns `WarnUnusedVar` (3010, only under `--warn-unused-var`) when `nuses <= nwrites` and the name does not start with `_` | none | none |

The absences are the point:

- **A field is never storage in its own right.** It has no `llvmvar` and no
  scope; it is always reached through the struct holding it, and its `index` is
  a GEP or `extractvalue` position.
- **A folded copy is a field node that lives in a namespace and never in a
  field list.** It is a copy of the field it stands for — same type, permission
  and index within *that* field's type — plus a `hop`, so every reader that
  asks a field its type or permission is right without knowing it is a copy,
  and only a reader building an access or an offset walks the hop.
  `cloneFieldDclNode` never meets one, and clears `hop` on principle.

There is a fourth declaration node beside these three, in the same family:
`AliasDclNode` (`ir/stmt/aliasdcl.c`), a local spelling and a target. It is the
binding record — spelling, visibility bit, target — and it is what a type's
namespace holds for a folded method, overload set or macro method, what a
module's namespace holds for every name a global's `use` clause folded in, with
`through` naming the global, and what an `alias` statement is, with a type expression as
its target; `aliasDclResolve` follows a chain of them to the declaration. It
carries no `vtype`, no marks and no storage, so nothing here about type check,
flow or generation applies to it. The name is Jon's [Jon 19 Sep]: it joins the
declaration family, and the flow node that had held the name `AliasNode` — one
adding holders to a reference count, nothing to do with names — was renamed
`RefCountNode`, because he judged that use of the name not acceptable. He asked for it
as a general node from the start [Jon 20 Sep]: *"which we're going to need for
all kinds of other stuff later, which can point to a node of any kind of name
node, and it operates in its stead with transitivity."*

**A global carries the fold clause a field carries**, `FoldClause *fold`, and it
is the one `VarDclNode` slot no local or parameter uses: a global is the
one-instance analogue of a field, so the same clause folds its type's members
into the module ([module](module.md), "Name resolution").
- **A constant has no storage and no symbol.** `genlGlobalSyms` has no
  `ConstDclTag` case and `genlGlobalImpl` falls through. A use is generated by
  recursing into `value` at each site. Measured: `const K = 5` emits no `@K`,
  while `let g: i32 = K` emits `@g = constant i32 5`. So is a use whose address is
  wanted, to index it (`K[i]`) or borrow it (`&K`): `genlAddr` answers with the
  address of the literal `value` holds, a constant global for a constant array
  or string literal and a temporary for a struct or tuple one, which is only
  read ([literals](literals.md)). It must not reach `genlVarSym`, which would
  read an `llvmvar` a constant does not have.

## Constructors

| Function | Note |
| --- | --- |
| `newVarDclNode` | full initialization; `dclinfo` is cleared here and written when a global joins its module |
| `newVarDclFull` | takes type and value; otherwise as its sibling |
| `newFieldDclNode` | leaves `vtblidx` untouched |
| `newConstDclNode` | — |

**The clones clear the type check marks**, and must: `cloneVarDclNode` and
`cloneFieldDclNode` both strip `TypeChecked | TypeChecking`, because a clone is
a fresh unchecked node however far along its source got. Without that,
`inodeTypeCheck`'s declaration guard skips the clone entirely.

**A constant is cloned only in a generic type.** `const` is parsed in the
global statement area and in the braces of a struct or an enum that is not a trait
(below). A module's is never reached by `cloneNode` (cloning is entered on a
function, struct or macro body). A generic type's instance copies its members, a
const among them, in two steps like a static: `cloneConstDclShell` makes the copy,
clears the mark and `iNsTypeAddConst` binds it in the instance's namespace, and
`cloneConstDclFill` copies the type and value once every member has a copy
(`cloneStructNode`; `structCloneMapMembers` maps the original to the copy for
the uses in bodies). A trait's implementers copy their members too, which is why
`const` stays refused in a trait (`ErrorConstPlace`).

## Parse

`parseVarDcl` is shared by three very different sites, governed by flag words:

| Site | Flags | Stamps |
| --- | --- | --- |
| global (`parseFnOrVar`) | impl/sig, or sig alone for an `extern`; `ParseMayThreadLocal` | `VarInitialized`, then `modAddNode`, which records the module as owner and writes the declaration facts. `scope` stays 0. A `static` global carries `FlagStatic` and is otherwise the same: one copy per instantiation of the module, which is one copy today. `@threadlocal` after the `let` or `var` stamps `DclThreadLocal`, and `@workgroup` `DclWorkgroup`, which joining keeps; every other site refuses either attribute (`parseStorageAttr`). A `@workgroup` global has no initial value and needs none from an `init` (`modGlobalUninit`); `varDclTypeCheck` holds its type to a kernel's buffer's rule and refuses one that needs finalizing (`varDclWorkgroupCheck`, `ErrorWorkgroupData`) |
| local (`parseExprBlock`) | sig/impl | nothing — scope comes from name resolution |
| static local (`parseExprBlock`, after `static`) | sig/impl | `FlagStatic`, `VarInitialized`. One copy shared by every call of the function; the function becomes its owner in type check, and its storage is a global |
| type static (`parseStruct`, after `static`) | sig/impl | `FlagStatic`, then `iNsTypeAddStatic`, which records the type as owner, marks it initialized and binds it in the type's namespace beside the fields and methods. Not a field: no slot, no `index`, no receiver. Reached as `Type.name` from outside and by bare name from the type's own functions |
| type const (`parseStructItems`, after `pub`) | `parseConstDcl(parse, 1)`: the `;` before the `}` may be left out | `ConstDclNode` with `owner` set by `iNsTypeAddConst`, which adds it to the type's `nodelist` and binds it in the type's namespace beside the fields, methods and statics. No `dclinfo` (a constant has no symbol): privacy answers from `FlagPub`, as a module constant's does. Reached as `Type.name` (`fnCallNameResPath` binds the path to the constant, as it does a static) and by bare name from the type's own functions (`nametblHookNamespace`). A generic type's instance has its own copy (above), reached as `Vec3[f32].zero` (`fnCallTypeInstancePath`). In a trait it is read and refused (`ErrorConstPlace`) and not added |
| parameter (`parseFnSig`) | sig/impl, dropping to impl once one parameter has a default; in-list throughout, so a default is read as a simple expression and the comma after it begins the next parameter rather than a tuple | `VarInitialized`, `scope = 1`, `index`, `Self` inference. In a `&fn` signature, a parameter written as its type alone is not read by `parseVarDcl`: `parseFnSig` builds it, named `anonName`, and `parseFnSigSettle` turns a lone name into such a parameter once the signature is known to be a type ([parse](../phases/parse.md), section 4) |

`static` before anything that is not a variable — a function, a type, a
statement — is `ErrorBadStatic`, and the declaration is then parsed as if the
word were not there. A function has no per-call copy to share, so `static fn`
means nothing; a type's functions are the ones declared without `self`.

**`static` is one rule at three scales: one copy for all instances of the
enclosing thing, rather than one per instance** [Jon 18 Sep] — per call in a
function, per value in a type, per instantiation of a module. A generic type or
module has one copy **per instantiation** [Jon 25 Sep]: each instantiation is a
type or module in its own right, so "all instances" means all instances of that
instantiation. Measured 25 Sep: `Box[T]` with a static counter prints `1 2 1`
for `Box[i32]`, `Box[i32]`, `Box[f32]`, and a generic module's instance already
has its own copy of every global. At module scale `static` is therefore the same
as a plain global, and is kept so the word is spelled the same at every scale.
State shared across instantiations lives in an ordinary module the generic one
imports. *Jon's reasons.* On 18 Sep: *"each separate generic instantiation has
its own static, and that's exactly the way it should be."* On 25 Sep, settling
it against an earlier table that said "shared across every instantiation", his
deciding reason: a static may name `T` (`static cache: Option[T]`), so it cannot
be one storage across instantiations. *"Yep, sounds like we're okay."* The
survey put beside it: C++ and C# are per-instantiation throughout, Java shares
only because erasure leaves one class and forbids `T` in a static, and Rust
forbids generic statics. The `static { fn … }`
block that once grouped a type's functions is dropped [Jon 23 Sep]: a static
function is one with no `self`.

**The declaration-word rule is the same at all three.** `parseDclWord` reads `let`
(the `imm` permission) or `var` (the `mut` one); `parseDclPerm` substitutes the
default for no word written. An `imm` or `mut` written there is the old spelling:
`ErrorDclWord` names the word that replaces it, and the declaration is checked as
that word. Any other permission is `ErrorInvType` — so `ro` is refused on a
global, a local and a parameter alike. Only the default differs, and it differs by
*kind* rather than by site: `let` for all three of these, `var` for a field.

**`undef` is not an initializer.** `var y: i32 = undef` builds no `value` node
and stamps nothing: the declaration is exactly `var y: i32;`. Flow tracks the
variable as unvalued, so a read, a borrow, and a field or element stored into it
are refused until a value is given on every path, the first assignment releases
no earlier value, and a variable never given one releases nothing at its scope's
end. A global, a field and a parameter are pre-marked at parse as they are
without it; a field's `= undef` is a parse error, and a `let` or a declaration
with no type gets the refusals that the same declaration without `= undef` gets.

A parameter with a default value forces every later parameter to have one.

`parseConstDcl` requires the `=`. `parseFieldDcl` always allows one.

## Name resolution

`varDclNameRes`, in order: permission, type, then **`value` before the name is
hooked** — so an initializer cannot point at the variable it initializes.
Measured: `let z = z` inside a function is `ErrorUnkName`, not a circularity
error, because the name is simply not visible yet. At module level the same
shape *is* circular and is caught in type check instead.

Then, only when `pstate->scope > 0`:

- **Duplicate check** against the scope number of whatever is currently hooked,
  so an enclosing block's name shadows cleanly while a redeclaration in the same
  block is `ErrorDupName`.
- Stamp `scope` and hook.

**`fnSigNameRes` forces `scope = 0`** around a signature, so a signature reached
*as a type* does not leak parameter names — and, as a side effect, so the
parse-time `scope = 1` survives. `fnDclNameRes` hooks the parameters itself,
only when there is a body, so **the duplicate check on parameter names is a
loop of its own in `fnDclNameRes`**, run for every function declaration with
or without a body (`ErrorDupName` at the second; a closure's is
`closureNameRes`, a generator's `parseGenFinish`, a behaviour's the actor's
message struct). A function *type's* parameters are not asked: they bind
nothing.

`fieldDclNameRes` and `constDclNameRes` resolve their children and hook nothing.

## Type check

`varDclTypeCheck`, in order:

1. Check the permission — must be a type.
2. Check the declared type. **A non-type here abandons the rest of the
   function**, so such a declaration gets exactly one diagnostic and neither the
   literal nor the size rule runs. Steps 1 and 2 are held as a layout in flight,
   so a members queue the type's first layout fills is worked only once the
   instance is on the node: a method it holds may read this global
   ([type check](../phases/type-check.md), "Layout before members").
3. A **parameter** (`scope == 1`) whose type is a borrowed reference takes a
   copy of it carrying the caller band, scope 1 (`iexpScopedBorrowType`): the
   declared type is shared and carries none, and without it a parameter's
   borrow read as global, so `G = r` stored a caller's borrow into a global.
   What the parameter points at is then the caller's however it is reached;
   a borrow of the parameter's own storage is the function's
   ([references](references.md)).
4. No `value` and no declared type → `ErrorNoType`.
5. With a `value`: coerce it to the declared type; **infer only on success and
   only when the type is still `unknownType`**. A declared borrowed-reference
   type is a shared node with no lifetime, so on success the variable takes
   instead a copy of it carrying the coerced value's scope (`iexpCoerceType`),
   as an inferred one carries the value's own: the local keeps its
   initializer's lifetime either way, and returning or storing it is judged by
   it ([references](references.md)). Before that, a local's initializer has
   the temporaries it extends made hidden locals (`varDclExtend`, below).
   **A `var` variable, parameter or field that infers its type from a variant of an
   enum takes the enum** (`iexpMutDclEnum`, from `varDclTypeCheck` and
   `fieldDclTypeCheck`): the initializer is coerced to the enum, so another variant can
   be stored in it, and `narrowDeclared` still narrows a local to the variant it
   started as ([narrow](narrow.md)). Left as the variant: a `let`, a declared type, a
   `var` pattern binding (`FlagMatchBind`, the matched value's own storage under its
   variant's name), a variable the compiler makes (its name starts with `-`), a
   global or a static (globals are held, so they keep the type their initializer has),
   a variant of the generic itself (`var n = None`, whose type arguments nothing
   fixes, is refused as before), and one of an `@unsized` enum or any that does not
   coerce to its enum. A variant of a generic enum whose arguments the initializer
   fixes takes that instance (`var o = Some(5)` is an `Option[i32]`). A static function
   that returns a variant counts as a variant initializer.

   **KNOWN, NOT BUILT:** (1) a method only a variant has, called through a borrow of
   the variable (`(&a).m()`), is not found, because the narrowing that lets `a.m()`
   reach the variant ([narrow](narrow.md)) reads a name and not a borrow of one. (2)
   A variant's own by-value method (`d.drop()`) called on an enum-typed variable
   needs a dispatch on the tag that a value receiver does not have (`ErrorEnumValueDispatch`,
   1150). A program that needs either declares the variant as the type: `var d: Dv.Own = ...`.
   A writable borrow of the whole variable, a reference variable's included, also ends
   its narrowing (`narrowBorrowed`),
   so a field read after `&mut v` is `ErrorNarrowStale` for a variable that started
   as a variant.
6. **Literal rule.** `scope <= 1` — that is, a global or a parameter default —
   or `FlagStatic` folds the value (`litFoldConst`: an expression of constants
   becomes the literal it computes, [literals](literals.md), "Folding a
   constant expression") and then requires `litIsLiteral(value)`, unless the
   fold reported why part of it has no value. It admits literals, literal
   array and type literals, a value tuple of constants
   (`var g: (i64, i64) = 1, 2`), a borrow of a string literal (so a slice of one) or
   of an array literal of constants (`let g = &[1, 2, 3]`) or of a named
   constant holding either (`let g = &K`), a reinterpretation
   of a constant to a number or pointer (`let g: *u8 = 4096usize as *u8`,
   [literals](literals.md)), `null`, and
   a use resolved to a `ConstDclTag`, which is what makes `let g: i32 = K` legal.
   A static's value is its storage's initializer, written once before anything
   runs, which is why it is held to a global's rule wherever it is declared. The
   rule reads the value **after** coercion, so it must still be a literal once
   coerced: an untyped number literal adopts the declared type, an `f`-suffixed
   float literal or a constant's use widened to a wider number of its kind is folded into a
   literal of that type, and a string literal converted to a slice is a recast of
   a literal (all in [literals](literals.md)); a number conversion a coercion
   wraps around a constant expression is folded with it (`let g: i64 = K + 1`),
   but any other coercion wraps the value in a node that is not a literal. So
   `let g: f64 = 0.5`,
   `let s: &Array[u8] = "text"` and `const K = 5` then `let g: i64 = K` are legal. A constant is typed as its value is, an untyped
   integer one as `i32`, so `let b: u8 = K` is refused as a type mismatch, since
   `i32` does not coerce to `u8`. `constDclTypeCheck` reads the value after
   coercion too, so `const K3: i64 = K` is legal. **An exception: a `let`
   global.** Where the value is not a literal after the fold, `modAddSetup`
   (module.md, "Setups") takes it for a setup the module runs before its `init`,
   and `ErrorNotLit` is not reported (the one call that is no setup is core's
   `Atomic[T].of(c)` with `c` a constant: `vardclAtomicOfLit` replaces it by the
   type literal it builds, `Atomic[T](c)`, so the global's initializer holds `c` in
   writable memory and nothing stores it at start-up; the field is private outside
   core and the compiler bypasses that here, for `of` alone); a `var` global, a static and the other
   globals it names keep the rule. A local declared in the block that gives a
   global its value is no global and is never lifted: it is a local of the setup
   that runs the block and may be started by any value (nothing is reported at
   it; the global's own check decides, so a `var` global's block is reported
   once, at the global).
5a. **A function's static joins the function.** `dclInfoJoin` with the function
   as owner, so its symbol is spelled after the function (`tick.calls`) and two
   functions' statics of one name stay apart. In an `inline` function the body
   is copied into every caller, so a static there would be one copy per call
   site: `ErrorBadStatic`.
7. **Size rule.** `itypeNoSizeCause` — this is where a struct that holds itself
   by value is caught, and where one recursing through a reference correctly is
   not. A `#size` asked from a field's default while the layout is in flight is not that
   cycle; the refusal names the default (`fieldDclDefaultAsking`).

`fieldDclTypeCheck` differs three ways: it uses `inodeTypeCheckAny` on the
permission rather than demanding a type, which would let an unset one through —
every construction site supplies a real one today, the placeholder an `is` list's
name becomes and
`cloneFieldDclNode`'s `memcpy` included, so nothing reaches that laxity; a
default is always required to be a literal, folded and judged after coercion
as a global's or a constant's is, since it is type check that makes a
construction (`E(1, 2)`) or an array's fill the literal `litIsLiteral`
accepts, and the fold that makes `R | G` one, but a
default that is a sibling field's bare name is refused as non-literal before
type check, which with no `self` around a default could only report there is
nothing to reach it through (`nameUseTypeCheck`); and its size check is the
recursive-struct catch.

`constDclTypeCheck` has no permission, coerces, infers, then folds and
requires a literal.

### Temporaries an initializer extends

A temporary dies at the end of its statement ([Flow](../phases/flow.md),
"Temporaries"), but Rust extends one to the end of the enclosing block where a
`let`'s initializer borrows it, and Cone follows (`rec-methods.html#initfinal`). The
*extending positions* of a local's initializer are the initializer itself and,
recursively, the operand of a borrow or a recast in one, and each element of a
tuple, array or variant literal (`Some(..)`, a `TypeLitTag` with `FlagIndex`)
in one, and the final expression of a block in one (`{ ..; &mk() }`), and so
of each arm of an `if` or a `match` in one, as Rust 2024 extends them. What a
borrow there reaches is extended: the temporary at the root of
its place (`borrowTempRoot`: the value a field or an element is part of, or the
owning reference a dereference reads through — `&mk()`, `&mk().n`,
`&*mkso()`, never a place reached through a borrowed reference or a pointer);
so is the owner a recast lends there as a borrow (`let r: &R = mkso()`, read as
Rust's `&*`). A call's arguments, a method's receiver, a block's statements
before its final expression and a construction's arguments (`H(..)`) are
not extending.

An extended temporary becomes a **hidden local** of the block: a `VarDclNode`
named `tempLocalName` (`-temp`, which no source can spell), `uni` since only
the borrow reaches it, holding the temporary's expression, scoped as the
declared local, marked `TypeChecked` (its value is), and declared just before
the statement (`blockHoist`, [Block](block.md)); a name use of it takes the
expression's place. From there it is an ordinary local: released at the
block's end, drop-flagged, a loan root, its borrow scoped to the block.

**One a block's final expression extends is given its value in place.** An
arm runs on some paths only, and a block's final expression after the block's
own statements, which may declare what it reads, so its hidden local is
declared before the statement holding nothing (`value` NULL), and an
assignment of the temporary's expression to it is inserted into that block just
before its final expression (`varDclExtendEmit`, `VarDclExtend.inblock` and
`tail`): `let r = if c { &mk(1) } else { &mk(2) }` declares two, and each arm
assigns its own. A path that gives one no value leaves its drop flag clear, so
only the arm that ran finalizes its temporary at the block's end
([Flow](../phases/flow.md), "Drop flags"). What runs before an extended
temporary inside that final expression becomes a hidden local of that block,
ahead of the assignment; the block's code itself stays where it is, so an
element of a literal it is part of is moved ahead of the statement only when a
later element's temporary is (`VarDclExtend.ran`, counted per block).

The mechanics are in two halves, because a borrow is type checked before
anything shows whether it is extending. `blockStmtTypeCheck` opens a
`VarDclExtend` for each declaration (`pstate->extend`, saved and restored, so a
declaration in a nested block has its own; a function checked on demand gets a
fresh state). While it is open, `borrowTypeCheck` makes every temporary a
borrow is rooted in a hidden local (`varDclExtendTemp`), and the borrow checks
as a borrow of a local. Once the initializer is coerced, `varDclExtend` walks
its extending positions in the order they run, keeping each hidden local a
borrow there reaches (with what its own value extends, first) and making one
for an owner a recast lends (retyping the recast to the block's lifetime).
`varDclExtendEnd` settles the rest: a hidden local no extending borrow reached
goes back where it was, a temporary of the statement (`id(&mk())`,
`id(&*mkso())`), which a borrow points at until the statement's end, as one
outside any initializer is ([Flow](../phases/flow.md), "Temporaries").

**Order is kept.** A hidden local runs at its declaration, before the
statement. So an element of a literal that runs before an extended temporary
and is not a constant becomes a hidden local too, ahead of it (`pending`, made
hidden locals when the next one is declared); so do an extending index's index
expressions. `(f(), &mk())` runs `f()` then `mk()`.

**Circularity is not detected here.** It is in `nameUseTypeCheck`, which tests a
re-entered declaration whose type is *still* `unknownType`. That catches exactly
the three kinds that take their type from a value that might name them back — a
constant, and a variable or field with an inferred type. A constant with a
declared type whose value names it back is caught by the fold instead. See
[Type Check Phase](../phases/type-check.md), "Circularity".

## Flow

`varDclFlow` is four steps: push onto the flow stack; flow the initializer;
`flowHandleMoveOrCopy` it — a move deactivates its source, an lvalue read of a
counted reference gets a `+1`; then set `VarInitialized`. A static takes none
of them: its storage outlives every call, so it is not the block's to release,
its literal initializer moves nothing, and it was marked initialized at parse.

`nameuseFlow` is the only place the two flags are *diagnosed*.
`assignlvalrtype` also writes them, and is what makes deferred initialization
work: the mutability test is bypassed for a variable that holds nothing yet,
which is how a `let` local is initialized once.

Fields and constants have no flow participation at all.

## Generation

- **`genlLocalVar`** — alloca, then store the initializer if there is one;
  a construction by a declared init is instead handed the alloca, which its
  init fills in place (`genlNewInto`), so no temporary is built and copied.
  A static instead goes through `genlGloVarName` and `genlGloVar` the first
  time its declaration is reached, and the statement itself emits nothing:
  every use loads or stores `llvmvar` as it would an alloca, and `llvmvar` is
  the global (or, from a string literal, its address recast — see
  [literals](literals.md)). A type's static never comes this way: it is in the type's
  `nodelist`, which `genlGlobalSyms` and `genlGlobalImpl` walk as they do for
  a method, so it is named and initialized with the module's globals.
- **`genlParmVar`** — alloca **and store** the parameter's value, for every
  parameter unconditionally: `LLVMGetParam(fn, index)`, or for a C-named
  function the struct its C ABI passed as an integer or through a pointer
  (`genlFnDclParm`, [generation](../phases/generation.md), "C-named functions
  and the C ABI"). A parameter arrives as an SSA value but Cone lets
  you assign to it and borrow from it, so it needs storage. `genlAlloca` hoists
  it to the entry block, for a release build's optimizer to undo. A struct passed as a pointer
  that the body only reads (not `var`, never borrowed, nothing finalizing it:
  `genlParmInPlace`, from the `VarFlowLend` flags flow leaves) has its store
  marked, and `genlAggCopies` makes the pointer the variable's storage, so
  the body reads its caller's storage where it is ([generation](../phases/generation.md),
  "Lending a place to a call").
- **`flowlend`** (`VarFlowLend`) — what flow found of a local or parameter
  anywhere in its function: that it walked the declaration (`VarLendSeen`,
  `flowAddVar`), that something borrows it or a part of it
  (`VarLendBorrowed`), and that a borrow may write there, or a raw pointer is
  made of one (`VarLendWritable`, `flowLendNote`). Only ever added to, and
  cleared on a clone. Generation asks it before lending the variable's
  storage to a call (`genlLendable`).
- **`genlGloVarName`** then **`genlGloVar`** — `LLVMAddGlobal` under the symbol
  `nameSymbol` spells, marked constant for `let`, `thread_local` for
  `DclThreadLocal` (and then never constant), on a GPU target in address
  space 3, SPIR-V's Workgroup storage class, for `DclWorkgroup`, with
  `genlLinkage` making it internal when this object defines it (one byte
  longer, for a NUL, when the initializer is a string literal); then a null,
  string, or constant-expression initializer, or for a `@workgroup` global
  on a GPU target `undef`, which is none.
- **`index` does two unrelated jobs**: `LLVMGetParam` for a parameter, and the
  struct GEP / `extractvalue` position for a field.

## Hazards

- **`permGetFlags` will read a flag word out of whatever it is handed.** Its
  `assert(perm->tag == PermTag)` is nothing in a Release build, so a caller that
  might hold `unknownType` — which is what an unwritten permission was, before
  `parseDclPerm` applied a default — gets garbage rather than a diagnostic.
  Unwrap the name with `itypeGetTypeDcl` and check for `PermTag` before asking.
- **A field's permission governs exactly one thing: whether the field may be
  written**, and it does so together with the permission of whatever the field
  is reached through — the minimum of the two. It says nothing about sharing,
  because a field cannot be shared independently of its container: whatever
  permission reaches the whole is the ceiling on every part.
- **Field `index` is stamped three times** — at parse; at the end of
  `structNameRes`, once the traits it splices in have moved fields, so that a
  folded copy made then takes the right one; and authoritatively in
  `structTypeCheck`, after any trait spliced in for a generic instance. Only
  the last is trustworthy.
- **`vtblidx` is uninitialized** unless `structMakeVtable` assigned it, which it
  does not for private or enum-typed fields. A private field read through a
  virtual reference is refused before generation (`fnCallPrivateVtable`), which
  is what keeps generation from reading the hole.
- **`scope` is stamped by two different phases**, and the type check's
  `scope <= 1` literal rule silently reclassifies anything whose stamping was
  skipped — including the duplicate-name error path, which reports and falls
  through without setting it.
- **`flowtempflags` is the main walk's state as it goes, in source order**, the
  arms of an `if` joined after it; a loop's later passes are not in it. Do not
  read it as what the variable holds on every path to a point: that is the path
  walk's (`VarDropFlag` marks a variable for which it differs at a release).

## What lives elsewhere

- The order a declaration is checked in, and what it may answer mid-check: [Type Check Phase](../phases/type-check.md)
- Move-or-copy and the flow stack: [Flow Analysis](../phases/flow.md)
- Where mutability is actually enforced: [assign](assign.md)
- Field layout, the placeholders an `is` list becomes, and the vtable: [struct](struct.md)
- How a global's symbol is spelled and linked: [Names and Namespaces](../../../../doc/design/names-and-namespaces.md), "Symbols"; why cross-module linking is broken: [Generation](../phases/generation.md)
