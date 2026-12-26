How the compiler says something is wrong: the code, the message, the position,
and the rules for adding one.

Read this before adding a diagnostic, and before reusing an existing code.

*Provenance: read from source, cross-checked against `test/codes.toml`.*

## Principles — [derived]

⚠ **Read from source and cross-checked against `test/codes.toml`.** **Unchecked
is the claim that these rule rather than describe.**

1. **A diagnostic gets its own code.** Do not reuse an unrelated one for a new
   condition. Lookup failures, visibility errors and no-match errors must stay
   distinguishable — a scenario asserts a code, so two conditions sharing one
   cannot be told apart by any test. ▸ **Forbids** the convenience of the nearest
   existing code, and **settles** that the test suite is the constraint: a code
   is an assertion target before it is a message.
2. **The numbers are a published interface.** The compiler prints the number, so
   a renumber invalidates every expectation at once and none of them loudly. ▸
   **Forbids** tidying the ranges. **Retirement leaves a hole**; holes are
   cheaper than renumbering.
3. **The cause goes in the message, not in a second code** — but only where the
   codes would be indistinguishable except by wording. Section 4 is where that
   line sits.

## The ranges

| Range | Kind | Counted as |
| --- | --- | --- |
| 0–99 | process exit codes | not a diagnostic |
| 1000–2999 | errors | `errors` |
| 3000+ | warnings, `WarnCode` upward | `warnings` |

`code < WarnCode` is the whole of the error/warning distinction. The two
counters are separate, which matters because **warnings never gate**: the flow
analysis gate and the two `fnDclTypeCheck` early returns all compare `errors`.

Exit codes are their own thing and they abort immediately rather than being
counted: `ExitError` (1), `ExitNF` (2, source file not found), `ExitOpts` (4),
`ExitGen` (6); 5 is a retired code and stays a hole. `ExitGen` covers both
unrecoverable internal failures: code generation that could not proceed, and a
compiler invariant that did not hold.

## Reporting

| Function | Position from | Use for |
| --- | --- | --- |
| `errorMsgLex` | the lexer's current token | the parser — this is its workhorse |
| `errorMsgLexAfter` | the end of the token before the lexer's current one | something that should have followed a token: the `;` ending a statement, reported at the end of the statement rather than on the next line's first token |
| `errorMsgNode` | a node's stored position, **plus the instantiation trace** | every phase after parsing |
| `errorMsg` | nothing | when there is no position to give, which should be rare |
| `errorExit` | prints and exits | only where continuing is impossible |
| `errorUnreachable` | a node's position, then exits `ExitGen` | a state the compiler had ruled out — never a bad program |

**`errorMsgNode` walks `instnode`** to print "as instantiated by…" outward from
the reported node, capped at `ErrorInstTraceMax` (4). Ordinary code nests one or
two deep; the cap exists so a runaway expansion does not bury the diagnostic
under hundreds of identical frames.

**A node built after parsing takes the lexer's current position**, which is end
of file. Call `inodeLexCopy` on anything injected, or the diagnostic points at
nothing. This is the single most common way a new diagnostic comes out wrong.

## Adding one

1. Add the code to `shared/error.h` **with an explicit value**, at the end of
   its block, in declaration order. **The next free number is the highest in use
   plus one, not the next number after the block you are writing in** — a block
   sits where it reads best, and its neighbours' numbers say nothing about what
   is taken.
2. Add the same name and number to `test/codes.toml`. The runner compares that
   table against the header **before any case runs** and fails naming exactly
   which codes moved. Regenerate with `python test/run.py --bless-codes` and
   read the diff rather than trusting it.
3. Add a scenario that provokes it, in the owning group. A new `ErrorCode` lands
   with the scenario that produces it — see [Test Suite](test-suite.md).

Explicit values in the header are what remove the renumber hazard at the source;
the pinned table is defence in depth, catching a code added without following
the header's convention.

**The runner also refuses two names for one number**, which is principle 1 made
mechanical. The pinned table compares names to numbers and so cannot see a
collision — both names are present and both agree with the header — but the
corpus matches a diagnostic on the number alone, so two conditions sharing one
are indistinguishable to every scenario that asserts either. Where a collision
has to be resolved, the later-added code takes the next free number and the
older one keeps what it published.

## When one code carries several causes

`ErrorNoSize` is the worked example, and the reasoning generalizes. A type can
fail to have a size six ways — `@opaque`, a trait or an `@unsized` enum, a
function signature, a struct with an unsized field, a body whose length a
reference carries (`str`), and a type still being laid out. All six report
`ErrorNoSize`, and the cause is named in the message. The function-signature cause
is also met with no variable to hold it: a function's name written as a statement or
as the value `_ =` takes (`f;`, `(f);`) reports it, naming the call that was probably
meant (`nameUseNoValue`). A whole value of an open trait stored over, through a
reference or a pointer, reports it too (`byValueOpenTrait`), naming the fields as
what may be stored.

**Six codes would be indistinguishable to everything except the wording**, and
the wording is what the author actually needs — each cause has a different
remedy. So the test is not "is this a different condition?" but "would a caller
ever branch on which?" If nothing would, one code and a specific message is
right.

`ErrorEnumExtends` is the same shape, over what an enum extending another may name
and declare: a base that is not an enum, a base that is itself, a discriminant of
its own, a member its copies of the base's variants could not be given — a
requirement, a common field, a macro or an `is` — and no variant at all. A generic
base written with the wrong number of arguments, none included, is not among them:
it is `ErrorArgCount`, the code every instantiation's arity wears. Nor is a member
declared under a name the base has: that is `ErrorExtendsOverride`, the code a
struct enrichment wears for the same mistake. One question — is this
relationship declared correctly — with the cause in the
message.

`ErrorMove` (1048) is a variable used where it holds no value, whatever the cause
and the use: its value moved out, or never given on every path (a loop's earlier
pass included), met by a read, a move, or a borrow — `&c`, `&mut c`, a method's
receiver, a borrow of a field of it — and a field or an element stored into a
variable that holds no value on every path, or whose whole value was moved out
on some. The remedy is one edit, to give the
variable its whole value first; the message says which use and whether it is
every path or some ("has not been initialized", "may not have been given a
value", "stored only into a variable that holds a value", "not stored into a
variable whose value has been moved out", "moved out").
A method cannot fill in a variable it borrows before it holds a value.

`ErrorMoveRawPtr` is a value that finalizes or owns moved out through a raw pointer, which owns
nothing: `*p` handed back, bound, passed or built in, an element `p[i]`, what a `*Uni[T]` points
at, and a field list `(*p).(a)`, which moves `*p` whole. Whatever holds the place still finalizes
it, so the value would be finalized twice. It is not `ErrorMoveOut`, the move through a borrowed
or a shared owning reference, because the remedy differs: the message names `mem.readRaw(p)`, which
moves the value out and leaves the place holding nothing, the caller's promise. Reported by flow
(`flowRefuseMoveThrough`) at the dereference or the index; a field reached through the pointer,
`(*p).d`, is `ErrorMoveField` first, as any field is. The body of an `@intrinsic` function, which
only core declares, is not refused: `readRaw`'s fallback is `{*p}`. A copy read through `*p` never
is. Reading one place twice with `readRaw`, and what a raw pointer may point at in general, are not
checked: they belong to `trust`, which nothing requires yet.

`ErrorTypeVariant` is a variant declared as a type (`Ok(i32);`) used where it has
nothing to give: written in an enum that has fields in common, whose variants all
name what they hold (parse), or bound through a reference into a managed value, whose
contents cannot be lent as a binding yet (type check). The message says which, and
what to write.

`ErrorPatManaged` is a match pattern written as a managed reference, `+Rc-mut
Circle`: a pattern names only the variant, and the matched value supplies the
reference, its region and its permission (parse).

`ErrorDclWord` is `imm` or `mut` where a declaration's word belongs (parse): a
declaration starts with `let` or `var`, and the two are the permissions of a
reference. One code for every position that takes the word -- a global, a field, a
static, a parameter, `self`, a closure's parameter and its state entry, a local,
the binding of an `if` or a `case` -- because the remedy is the same edit, and the
message names the word that replaces the one written. The old word is read as that
replacement, so the declaration parses and checks as it would have and nothing
after it is reported twice. A permission that is neither (`ro`, `uni`, `opaq`,
`mut1`) stays `ErrorInvType`, and `let` or `var` where a name belongs is
`ErrorNoName` on a function and `ErrorNoIdent` on a variable.

`ErrorTailSemi` and `ErrorTailOpen` are the two ways a block's last line, an expression, can
have the wrong end (parse). A `;` delimits statements, so a block that ends in one ends in an
empty statement, which has no value: the `;` is left off where the block's value is used and
kept everywhere else. `ErrorTailSemi` is a `;` where the value is used (after an expression, or
after an `if`, `match`, loop or block, which delimit themselves but are followed by an empty
statement all the same) and is pointed at the `;` to remove; `ErrorTailOpen` is no `;` where it is not used and is pointed at
the line. Neither looks at the type of the line, so a line that gives no value is refused with
the same code. They are the parser's, one code each for every kind of block (a function's body, an `if` or `match`
arm, a block that is an operand, a macro, a loop's `else`, a loop's body), and a closure that
is given its type, which type check judges (`closureContextTail`).

`ErrorRadixDigit` and `ErrorRadixFloat` are the two ways a binary (`0b`) or octal (`0o`)
literal can be malformed (lexer). `ErrorRadixDigit` is no digit after the prefix (`0b`, `0o`,
`0b_`), pointed at the prefix's letter, or a digit the radix does not have (`0b2`, `0o8`),
pointed at that digit. `ErrorRadixFloat` is a fraction, an exponent or a float suffix on
such a literal (`0b1.0`, `0o7e2`, `0b1f32`), pointed at the `.`, the `e` or `p`, or the
`f`: the literal is a whole number. A decimal literal's `p` exponent (`1p3`) is the same
code, said once at the `p`: `p` is a hexadecimal literal's exponent, a decimal one writes `e`.
Each literal is reported once, and a reported one is
read on as the integer 0 so nothing is said again about it. Hexadecimal is not held to
these rules (`0x` is read as 0).

The three pattern-binding codes are the shape of a name bound inside a variant, after the `let` or
`var` that is in front of the whole pattern, `case let Some(n)` (`parseBindVarDcl`).
`ErrorPatBindCount` is a variant whose parentheses hold no name or several (`Some()`,
`Response(head, body)`): a variant takes exactly one name and is never read by position.
`ErrorPatBindNested` is anything else in the parentheses (`Some(Ok(x))`, `Some(3)`,
`Wrapper(f(x))`): patterns do not nest, and a value does not go in them. `ErrorPatBindForm` is a
binding that is neither a variant with its name inside nor a function's pattern: a name written
before the variant, a variant with no parentheses, an `=` or an `else` missing from a binding
that needs one, or a declaration of a name followed by `else`. Without the `let` or `var`, a call
shaped pattern is a value compared by equality and none of these applies.

`ErrorRangeBare` is a range written with a bare `..` before an end, in an index (`a..b`, `..b`),
a case pattern or an `each` (`case 'a' .. 'z'`, `each i in 0 .. n`). A bare `..` does not
say whether the end is in the range, so it is refused with the two spellings that do: `..=`
includes the end and `..<` stops before it. Pointed at the `..`, and read on as `..=` so the rest
of the range is checked. It is not reported where no end follows (`s[a..]` runs to the end, `s[..]` is the whole): there is no end to include or leave out.

`ErrorTargetCount` is two or more targets given a number of values that is not theirs, in a
declaration (`let q, r = f();`) or an assignment (`a, b = 1, 2, 3`), more or fewer, from a
call or from a list. Each target takes exactly one value; a target for a value the code does not
want is `_`. `ErrorOneTarget` is one target that is not a tuple given a list of values (`x = 1,
2, 3` for an `i32` `x`): a single target takes the whole of what it is given. `ErrorDestructForm`
is a declaration of several names that is not `let a, b = values;`: no `=` after the names, or a
type written on `_`, which takes a value and drops it. The values are type checked all the same.

`ErrorNewNotRegion` is `new` written before a type, `new Point(1, 2)`, `new List[i32]()`, `new
Rc[mut, Node](1)`. A construction is a type's name with parentheses, whatever region it is
allocated in; `new` is written only before a dynamic region, a region whose state is a value,
`new a[Node](1)` (a variable or a path of fields followed by brackets, which
`typeLitNewNamesRegionValue` tells from a type once names are resolved). Reported by name
resolution (`fnCallConstructNameRes`), once, at the `new`, so a program refused for it is
checked no further; the word is taken as not written, and the construction goes on as the
call of the type it is. `trynew` is not refused.

The five field-list codes are about `x.(a, b)`, which names the fields of a struct, or the
numbered elements of a tuple, `t.(0, 2)` ([destruct](../nodes/destruct.md)). `ErrorFldListForm`
is a list that holds something that is no name or number (the parser: `x.()`, `x.(a + 1)`,
`x.(f(1))`), mixes names and numbers, or names a tuple's element or numbers a struct's field
(type check). `ErrorFldListDup` is a field named twice. `ErrorFldListUnknown` is a name the
struct has not (the message lists its fields), a field it holds only through another by a `use`
fold, or a tuple element past the end. `ErrorFldListFinal` is a struct, or a variant whose enum,
declaring a `final`: its finalizer needs the whole value, so it is not taken apart, whether the
list is written in the type's module or outside it. `ErrorFldListType` is a list on a value with
no fields, a number, an array or a function; a generic's body is checked for the type it is
made for, so a type parameter instantiated with one is refused here. A private field named
outside its module is `ErrorNotPublic`, as for any field, and a move-type field taken through a
borrow is `ErrorMoveField`, as `x.a` gives it.

`ErrorMatchNotExhaustive`, `ErrorMatchUnreachable` and `ErrorMatchColumn` are what a match
must cover. A match that does not cover every variant of its enum, both values of its bool or
every combination of its columns, and has no `else`, or whose cases cannot be shown to
cover (numbers, characters, text), is `ErrorMatchNotExhaustive`: the message names what is
missing. A case, or an `else`, that can never run is `ErrorMatchUnreachable`. They are two
codes because the remedies are opposite (add a case or an `else`; delete one). A misuse of
the columns of `match a, b` (a `_` in a match of one value, too few or too many patterns in a
case, a column that binds a variable) is `ErrorMatchColumn`, at parse.

`ErrorMatchUsing` and `ErrorUsingForm` are about a pattern a function runs, `using f(args)`. A match
with one that does not end in `else` is `ErrorMatchUsing`, at parse: what a function matches only
running it says, so the rest is the writer's to say. Every other misuse is `ErrorUsingForm`: `using`
without the call of a function, a binding by `using` that is a declaration with no `else`, and a function
that gives the wrong thing, which type check finds (a binding whose function gives no Option, a test
whose function gives an Option). A binding in a column of `match a, b` is still `ErrorMatchColumn`.

`ErrorRegionMark`, `ErrorRegionNew` and `ErrorRegionHead` are about a type's memory region. A
type declaring `CarriesRegion` that declares no init, or an init whose last parameter is not
`region: *MemRegion`, is `ErrorRegionMark` (name resolution). An allocation in a region,
`new a[T](...)`, written with a `trynew`, a permission other than `mut` or `imm`, `imm` where
the region's type declares no `allocImm`, a permission and no type, or more than a permission
and a type in its brackets is `ErrorRegionNew` (type check). One whose head `a` is a value that is not a region (a struct whose first field is a
public `*MemRegion`) and does not lead to one (a type with an `allocRegion` method giving
a region value, as an actor's state has) is `ErrorRegionHead`. A function stored into a
`MemRegion`'s `allocFn`, `resizeFn`, `releaseFn` or `sizeFn` (a literal or an assignment) that runs an
include-file function with an `@reshapes` record is `ErrorRegionHook` (flow; `shapeHookRecordCheck`).

`ErrorActorLocalUse` and `ErrorActorGcPiece` are about an actor's own region. A type
declaring `ActorLocal` that is not a traced region ref is `ErrorActorLocalUse`
(`regionActorLocalUseCheck`). An allocation in an actor-local region from the body of a
`parallel each` (a call of the actor's `allocRegion`, which `new self[T]` is, or a direct
`ActorGc[...]()`) is `ErrorActorGcPiece` (`gcPieceVisit`, from the loop's body check and
again from `actorCheckAll`).

`ErrorGcTraceElementsShape`, `ErrorTraceRoot` and `ErrorTraceKey` are about what a collector
can reach. A type declaring `GcTraceElements` whose `gcTraceElements` is not `fn
gcTraceElements(self: &mut) I`, `I` a cursor declaring `is Iterator[&mut E]` with `E` a sized
type, is `ErrorGcTraceElementsShape` (type check). A local, a parameter, or a value of a traced
region, whose type needs tracing and cannot be traced (it holds a raw pointer to a value that
needs tracing, with no `GcTraceElements`, or an owner a trace cannot pass through) is
`ErrorTraceRoot`. A type argument that holds a traced reference, of a type whose
`gcTraceElements` does not give references to it (a dictionary's key), is `ErrorTraceKey`.

`ErrorBuildDesc` is a third: a build description that cannot be read, whether a
setting is unknown, set twice, badly valued or written after the module, a line
is malformed, a child module, an import or a package line is named twice, a
package line is written after the module, a module's import line names a
different file from the package line of the same name, or a module lists no
file. The description is written by a tool, and every cause has the one remedy
of fixing the line reported, so nothing would branch on which. What the
description says about the *source* is not among them: a `mod` line naming
another module is `ErrorBuildModName`, and an import it provides nothing for is
`ErrorBuildImport`, each its own condition with its own remedy. The first is kept
apart from `ErrorModName`, the same mistake against a folder's or a file's name,
because what is wrong differs — the description or the file — and so does who
fixes it.

`ErrorCAttr` and `ErrorBadExtern` are the same shape over the two C-interop
words. `ErrorCAttr` is a `@c` that is malformed (an argument other than a
string and `system`, an empty function symbol) or written where there is no one
symbol for it to name (a type, an anonymous, generic or `inline` function, a
trait's or a generic type's method), and the retired `extern system`; the one
remedy is to move or drop the marker. `ErrorBadExtern` is `extern` on what its
user needs the body of (an `inline` or generic function, a trait's or a generic
type's method) or on what is not a function or global; the remedy is to write
the body, or the declaration, without it. A `@c` that is well formed and says
nothing — a bare one on a function its C-named module already names — is kept
apart as `ErrorCNameTwice`: the marker is right in itself, and what is wrong is
that the module already said it. A `@c` whose final name is well formed as a
string but is LLVM's name for an intrinsic (it begins `llvm.`) is
`ErrorLlvmName`: not a malformed marker, so not `ErrorCAttr`, and the remedy is
a different name. It is judged on the final name, so a module's prefix `llvm.`
is reported at each declaration it would give such a name, saying the name built.

One C name declared by two declarations of one compile is one symbol, and what
can be wrong with that takes two codes, because the remedies differ.
`ErrorCNameConflict` is two declarations that do not agree — functions of
different signatures or calling conventions, globals of different types or
permissions, a function and a global, or a C name the compiler already uses for
a symbol of its own — and the remedy is to make them say the same thing, C's
"conflicting types". `ErrorCNameDefTwice` is two that agree and both have a
body (or a value) the linker would see; the remedy is to delete one body. Both
are reported by generation, at the declaration generated second, naming the
first.

`ErrorNoAliasAttr` (1623) is the provisional `@noalias` on a function that cannot carry it,
reported by generation: one whose return is not a pointer or thin reference, or an `inline`
one whose value is not the call that allocates. The remedy is to drop the marker or fix the
return.

`ErrorSoaNoColumn` (1624) and `ErrorSoaRowBorrow` (1625) are raised by type check on a row of a
type declaring `SoaLayout` (`SoaList`): `ps[i].f` where `f` is no field of the row type, and a
borrow of the whole row, or a change of it in place. See type-check-reasoning, "A row of a
`SoaLayout` type".

A module trait and a module's conformance to one take four codes, split where
the remedy is: the author of the `mod` line, of the trait, or of the module's
declarations. `ErrorModIs` is a `mod` line's `is` that does not name one module
trait by one name — a struct's trait, a module or anything else not a module
trait, a path, a list — or is written before `extends`; the remedy is on that
line. `ErrorModTraitBody` is a trait's member that is not a function or a
global, or is a generic function or declares an overload name; the remedy is in
the trait. What conformance finds is two conditions a reader would tell apart:
`ErrorModTraitMissing`, a requirement the module declares nothing for (declare
it), and `ErrorModTraitMismatch`, a declaration under a member's name without
the member's shape — not a function or not a global, another signature, type or
permission (change it). A name nothing binds is `ErrorUnkName`, a path through a
module trait `ErrorAbstractMeth` and `extends` naming one `ErrorModExtends`, each
the code the same mistake wears elsewhere, and `use` written before `is` is
`ErrorBadFold`, as it is before `extends`.

`ErrorImportLoop` is one code for every loop in the module order, whatever its
edges: two sisters importing each other, a ring of three, a child importing a
name of its parent (a loop through containment), a module importing one that
extends it, and a chain of `extends` alone. The remedy is always the same —
break the loop, usually by moving what the modules share into a sister they
all import — and the message names the modules round the loop and each step,
which is what tells the cases apart. A chain of `extends` alone is a loop like
the others, so it wears this code, and `ErrorModExtends` keeps what an
`extends` may not name. Its message has the
shape Congo's has for the same loop, so a direct `conec` run and a Congo build
say one thing.

A module's `init` and `final` take three codes, split where the remedy is.
`ErrorModLifecycle` is a declaration under either name that is not the one the
program's stitched init and final call — `fn @initpure init()` or
`fn final()`: one taking parameters, returning a value, generic, `inline` or
declaring an overload name, an `init` without `@initpure`, anything but a
function under either name at module scope — and a module that needs the `drop`
it is given while declaring a `drop` of its own, and a C-named module's `init`
that depends on a Cone-named module with an `init` of its own (the C runtime runs
the C-named one first, `pgmCInitCheck`); the remedy is on that
declaration, and the message names the cause. `ErrorGlobalUninit` is a global
declared without a value that no `init` of its module assigns — its module
declares none, or its `init` never does; the remedy is to assign it there, or to
give it a value. What `init` does wrong with such a global wears the code the
same mistake wears for a local: a read before it is assigned is `ErrorMove`, a
second assignment of a `let` one `ErrorNoMut`. `ErrorLifecycleNamed` is a use of
either function in an expression — a call, a borrow (`&extra.final`), the bare name
inside its own module, or a path from any module — whether it is `pub` or not: the
program runs each once, so the remedy is to delete the use, and no visibility
makes it right (`ErrorNotPublic` would send the author to make it `pub`).
It is pointed at the name (`nameUseLifecycleNamed`). A fold naming one — a list
item, or a `but` after a star, which passes both over unasked — is `ErrorBadFold`,
as it is for `final` and `clone`.

A generic module takes three codes, split where the remedy is.
`ErrorGenModBare` is the generic named without type arguments where only an
instance has members — a path through it, a standalone `use`, an import's `use`
clause, `extends`, a default fold on its own `mod` line; the remedy is to name
an instance, `stack[i64].push`, or to stop folding. `ErrorGenModBody` is what a
generic module holds that an instance is not yet built for — a module trait, a
generic submodule; the remedy is in the generic module, and the code retires piece by
piece as the clone learns each. `ErrorGenModRoot` is an executable's root
declared generic; the remedy is to move the generic module under a root. What an
instance is given that is not a type, or the wrong number of arguments, wears
`ErrorNotType` and `ErrorArgCount`, as for a generic type, and a member an
instance lacks or keeps private `ErrorUnkName` and `ErrorNotPublic`, as through
any module; `@c` on a generic module is `ErrorCAttr`, as on a generic function.

A file's header takes two codes, one per rule, since each remedy is a different
edit. `ErrorNoModDcl` is a module's first file — its designated file, a lone
file, the first a build description lists — whose first statement is not its
`mod` line, `mod trait` included; the remedy is to write `mod name;` there, and
the message names the name. `ErrorImportLate` is an `import` that is not right
after the `mod` line: after any other declaration of the designated file, or
anywhere in a file of the module that has no `mod` line [Jon 23 Sep]. The
remedy is the same edit either way, to move it up next to the module's other
imports, and the second message names the designated file they are in. A `mod` line in the wrong place stays `ErrorModDcl`: that is the
declaration the module already has, or one a file may not make.

A thread-local global takes four codes, one per rule, since each remedy is a
different edit. `ErrorThreadLocalPlace` is `@threadlocal` anywhere but after a
module global's `let` or `var` — on a local, a function's or a type's static, a
parameter, a field, a module trait's global, after `fn` or a type's keyword, or
before the `let` or `var` — one code for every position, because the remedy is the
same for each: drop it, or move it to a global at module scope, after `var`.
`ErrorThreadLocalImm` is one on a `let` global, where a copy per thread of a
value no thread changes buys nothing; the remedy is `var`, or no attribute.
`ErrorThreadLocalInit` is one with no initial value and not `extern`, which a
module's `init` would assign on its own thread alone; the remedy is a literal
value. `ErrorThreadLocalFinal` is one whose type needs finalizing, since
nothing yet finalizes a thread's copy as its thread ends. An initial value that
is not a literal wears `ErrorNotLit`, as on any global (a `let` global of a Cone-named module is the exception: its
other values are setups, `ErrorSetupCycle`).

A `@workgroup` global takes four codes on the same plan. `ErrorWorkgroupPlace`
is `@workgroup` anywhere `@threadlocal` would be misplaced, and also beside
`@threadlocal`, since a global has one storage; `ErrorWorkgroupImm` is one on
a `let` global, which nothing would ever write; `ErrorWorkgroupInit` is one
with an initial value, zero among them, since a workgroup's copy starts
undefined; `ErrorWorkgroupData` is what it holds, held to a kernel's buffer's
rule (32-bit numbers, their atomics, structs and fixed arrays of them) or a
type that needs finalizing. `ErrorGpuAtomicPlace` is an atomic operation in a
kernel on memory no other invocation reaches, a local or a global not
`@workgroup`: found only once everything is inlined into the kernel, so it is
reported by generation, at mem's call where the program wrote one, else at
the kernel.

The built-in marker `AtomicValue` takes three codes, again one per remedy.
`ErrorAtomicValueShape` is the marker on something that is not a struct of
exactly one field — a trait, an enum, a variant, a struct of none or several —
whose remedy is to change what declares it. `ErrorAtomicValueType` is its one
field of a type no atomic operation acts on, reported at the field, or, for a
generic's instance such as `Atomic[f64]`, at the outermost place the program
named it; the remedy is the type argument. `ErrorAtomicValueConst` is a `const`
whose type holds an atomic value anywhere inline, whose remedy is a global.
`is Copy` beside the marker is `ErrorCopyMove`, the code for every type that
moves and says Copy. `ErrorAtomicPlainWrite` is an assignment or swap over a
place holding an atomic value, reached through a reference that is not `uni`
(a `&mut`, an `Rc[mut, T]`): it is reported at the place, and the remedy is the
atomic's own `store` or a unique path. A lock guard's `&mut` is refused on
purpose (design chat, 2 Nov): the lock excludes only other lock holders, and an
atomic is read without the lock, so a plain write could tear under a lock-free
reader.

`ErrorEnrichFinalSkipped` is a by-value conversion (a copy, a move, an argument, a
return, a field, an owning `Uni`/`Rc`, or an array) of an enrichment declaring its own `final`
into a type that has none, or a different one: the value would be dropped as the target and the `final`
never run. It is reported at the value converted, naming both types; the remedy is
to keep the value typed as the enrichment or lend it as a `&` reference.

Core's `Hash` takes three, one per remedy. `ErrorHashNoEq` is a type declaring
`Hash` with no `==`, whose remedy is to write one, reported on the type.
`ErrorHashFloat` and `ErrorHashField` are the two fields the compiler cannot
supply a `hash` over, reported at the field: a float, whose NaN is not equal to
itself and whose -0 equals 0, so that no hash of its bits agrees with its `==`,
and a type that is not `Hash`. Both are cured in the type declaring `Hash`, by
a `hash` of its own that feeds what identifies it, or by leaving the field out
of the key; the second also by declaring the field's type `Hash`.

An enum that lists `Hash` or `Eq` and writes no `hash` or `==` is held to the same errors for its variants'
payload fields, named `Variant(_)` for a `V(T)` variant and `Variant.field` for a record variant.

`ErrorTruthOutsideCondition` is a value of a type with `isTrue` (a number, `Option`, `Result`, a user type)
where a bool is wanted outside a condition: a `let` typed `bool`, an argument, a return, the operand of a
bool's `&&` or `||`. `isTrue` is inserted only in an `if` or `while` condition and under `!`; the remedy is
`x.isTrue()` (for a number `n != 0`). An `Option` or `Result` as the right operand of a bool's `&&` or `||`
keeps `ErrorOptionLogic`. The conversion is built anyway so nothing more is said of the value.

Core's `Eq` takes one. `ErrorEqField` is a field of a struct that declares `Eq` and
writes no `==` whose type has no `==` against itself (an array, a tuple, a struct
declaring none), reported at the field. The remedy is an `==` of the struct's own,
or an `==` for the field's type.

Core's `Clone` takes one. `ErrorCloneField` is a field of a struct that declares
`Clone` and writes no `clone` whose type is neither Copy nor Clone (a struct that
moves and has no `clone`, a unique owner, a `&mut`), reported at the field.
The remedy is a `clone` of the struct's own, or a `clone` for the field's type.

Core's `Default` takes one. `ErrorDefaultField` is a field of a struct that declares
`Default` and writes no `init` that has neither a declared `= value` nor a type that
is `Default` (a number, `bool`, or a type declaring it), reported at the field. The
remedy is a `= value` on the field, an `init` of the struct's own, or declaring the
field's type `Default`.
`ErrorDefaultInit` is a struct that declares `Default` and writes an `init`, none of
whose inits can be called with no arguments (the region of a CarriesRegion type, and
parameters with defaults, may be left out), reported at the struct. The remedy is an
init that needs none, or not declaring `Default`.

`ErrorNoText` is a value sent as text to a text receiver (a String, a writer, the
console, a trace message) whose type has no `toText(self: &, out: &uni TextOut)`,
reported at the value, naming its type and the method. A type's own `toText` is
the remedy; `print <- x` of a raw pointer, a list, a tuple or an enum without
one is this. (A receiver's own `<-` is tried first, so a `List` receiving a
point still appends it and is never this.)

`ErrorLend` is a type body's `use T via m` that cannot lend: `m` is no method
the type declares (a name nothing binds, or a field), `T` is an enum, a trait or
the type itself, or the clause admits a member of `T` that is not a method (a
field, a static), reported at the clause or the item. What the clause names
wrongly in the ordinary way keeps the fold's codes: a name `T` lacks is
`ErrorNoMbr`, a private one `ErrorNotPublic`, a name the type already has
`ErrorDupName`, the body's `final` or `clone` `ErrorBadFold`.

A generic's constraints take seven codes. Two are what a clause refuses at an
instance, and their remedies differ in whose code changes: `ErrorWhereUnmet` is
an instance of a generic function or type whose arguments do not satisfy a
requirement, reported where the program asks for it, whose remedy is the
argument; `ErrorWhereAbsent` is a method or function an instance of a generic
type does not have, its `where` clause unmet there, whose remedy is not to call
it on that instance. A clause joined by `||` fails either way as a whole, under
the same two codes. Four are the clause's own form: `ErrorWhereForm`, a shape
not built (a relation, a type expression, `!`) or an unclosed parenthesis,
refused by the parser; `ErrorWhereSubject`, a subject that is no type parameter
in scope; `ErrorWhereTrait`, an `is` naming no trait; and `ErrorWhereNoParms`, a
clause on a declaration with no type parameters to constrain. An annotation after
a type parameter's name that names no trait or integer type stays `ErrorGenParmConstr`, the code
for a parameter annotated in a way that is not built, as a macro's type
parameter given one is, and a generic module's. A macro's value parameter typed
by a trait, `[a: Ordered]`, is the same refusal as its type parameter
constrained by one, `[T: Ordered]`: what either would accept waits for generics
(an enum, and a reference to a trait, `&Ordered`, are types it may have). A macro's value parameter has
four codes of its own, one per remedy: `ErrorMacroParmType`, one written with no
type, whose remedy is to add one; `ErrorMacroSelfType`, a method's `self` given a
type or `lazy`, whose remedy is to remove it; `ErrorMacroParmAssign`, a body
changing a plain parameter, which is evaluated once into a variable nothing may
change, whose remedy is to make it `lazy`; and `ErrorMacroArgType`, an argument
whose type does not fit its parameter's, named in the message. `ErrorMacroParmAssign`
is reported at the change: where the macro is declared when no type is in
question (the parameter itself, or a part of it reached through no reference),
otherwise in each expansion by the store or borrow refusal that finds it (an
assignment, a swap, a mutable borrow, an operator or method changing it), in
place of `ErrorNoMut` or `ErrorBadPerm`. `ErrorMacroArgType` is reported at the
argument: a `lazy` one checked at expansion before it is substituted, a plain
one by its binding, in place of `ErrorInvType`. Type arguments given to a macro
that declares none are `ErrorMacroTypeArgs`; the wrong number of them is
`ErrorArgCount`, as for a generic; type arguments a use leaves off are
inferred from its plain arguments, then its lazy ones, and one that cannot be,
or is inferred two ways, is `ErrorInvType` with a generic function's wording.
One that only a `lazy` argument whose type is a closure's could fix is
`ErrorMacroLazyInfer`, its own code because its remedy is the macro's: the lazy
argument is checked as a copy, whose closure is its own, so the type arguments
are written out or the parameter made plain.
A generic's value parameter, `[N: usize]`, has four codes of its own:
`ErrorGenValueParm`, one declared in a way not built (not an integer type, a
constraint beside it, a `where` clause about it, on a generic type);
`ErrorGenValueArg`, an argument that is no non-negative integer literal the
parameter's type holds; `ErrorGenValueClash`, a number inferred two ways; and
`ErrorGenValueArith`, arithmetic over one in an array's size; `||` there, `[T: A || B]`, is `ErrorGenParmOr`, whose remedy is to
move the choice into a `where` clause.

A trait's associated type, `type Cursor: Iterator[T];`, takes two codes of its
own, each a form not built: `ErrorAssocUnsaid`, the trait named where no type
satisfying it says what its associated types are — a virtual reference to it,
borrowed or owning (`&<Iterable[i64]`, `Uni[Iterable[i64]]`) — reported at the
trait's instance; and `ErrorAssocEquality`, an equality (`Cursor = u8`) written
where it is not a constraint's trait: a type, an alias, a virtual reference or an
`is` entry. A constraint's equality, `C: Iterable[i64, Cursor = u8]`, has two
codes of its own: `ErrorAssocName`, a name the trait does not declare as an
associated type, or one written twice, and `ErrorAssocOrder`, a positional
argument after it (reported by the parser). An equality not met fails the bound as
`ErrorWhereUnmet`. The rest reuse a code of the same meaning: the associated type
given as one of the trait's arguments, `Iterable[i64, u8]`, is `ErrorArgCount`;
`C.Nope`, a name no bound of `C` declares, and `C.Cursor` where two bounds each
declare one, are `ErrorUnkName`, as `Bag.Nope` is; a type that does not say it,
or says what its bound refuses, fails the bound as `ErrorWhereUnmet`, or, where
it declares the trait with `is`, `ErrorInvType`, as an unmet requirement there is.

A condition on one entry of a type's `is` list, `is Move if T is Move`, is written
as a `where` clause's is, so its form and its clauses are refused under the same
three codes (`ErrorWhereForm`, `ErrorWhereSubject` -- which also takes a subject
that is not one of the type's own parameters -- and `ErrorWhereTrait`), with
messages naming it a condition on an `is` entry; an instance lacking the entry is
refused, where something requires it, as `ErrorWhereUnmet`. Three codes are its
own, one per remedy: `ErrorIsCondNoParms`, a type with no type parameters, whose
remedy is to drop the `if`; `ErrorIsCondCopy`, a condition on `Copy`, whose
remedy is to write it on `Move`; and `ErrorUnbuiltIsCond`, one on a trait's or an
enum variant's entry, which is not built.

That is a narrow licence, and the tell that it has been stretched is the
scenarios: **when a scenario needs a message substring to tell two uses of one
code apart, the substring is doing the code's job.** Wrong arity, a non-type
generic argument, a call that expects arguments and gets none, and arguments
given to a field access are four conditions a reader would absolutely
distinguish — so they are four codes, `ErrorArgCount`, `ErrorNotType`,
`ErrorNoArgs` and `ErrorFldArgs`, and `ErrorManyArgs` means only what it says.
A `name: value` argument anywhere but a type literal is `ErrorNamedArg`, one
code for a call, an index and a macro use, because the remedy is the same for
each: pass the value by position.

A constant expression with no value takes three codes, one per remedy
(`litFoldConst`). `ErrorConstOverflow` is a result its type cannot hold,
whichever operation produced it — an integer operation past its range, a float
one past its finite range, a float converted to an integer that cannot hold it
or to an `f32` past its range — since the remedy is the same: a wider type or
smaller operands. `ErrorConstDivZero` is a division or remainder by zero, and
`ErrorConstShift` a shift by the width or more. `ErrorConstChar` (1600) is a
constant converted to a `char` that is no code point (the run time gives
U+FFFD); `T.from(constant)` is refused so in any expression, a float into an
integer included (`fnCallNumberFrom`). None is `ErrorLitRange`, which
is a literal as written that does not fit; a constant whose chain of named
constants comes back to itself is `ErrorCircular`, the code every definition
in terms of itself wears.

A lifetime named where nothing checks it is `ErrorLifetimePlace`, wherever it
is written — a variable's type, a borrow, a construction's type arguments, a
function's brackets, or `'static` inside a parameter's type or declared by a
struct — because the remedy is one: name it in a signature's or a struct
field's type, or not at all. A lifetime named where it is checked but not
declared there is `ErrorLifetimeUndeclared`: a struct's field naming one its
brackets lack (a struct naming only one may leave it undeclared), a borrow of
none in a struct that declares lifetimes, or a `where` clause ordering one its
declaration does not have; the remedy is to declare it, or to fix the
spelling. A use naming a struct's lifetimes otherwise than it declares them —
too many, too few, or any for a type declaring none or for a name that is no
type — is `ErrorLifetimeArgs`, the use's own mistake. A lifetime comparison under `||` or `!` in a `where`
clause is `ErrorLifetimeOr`, apart from `ErrorWhereForm`: the form is one the
clause reads, and refused for what it would mean. A named lifetime that is
checked and broken is none of these: returned or stored where its lifetime
does not reach, nor one ordered shorter, is `ErrorEscape`, and a call that
could store it so, or a borrow not global handed to a `'static` parameter, is
`ErrorCallEscape`, as for any borrow that would outlive what it borrows.

An invariant lifetime has codes of its own, one per remedy. A value of one
brand where another is wanted -- another arena's key at an arena's `[]`, an
arena or key stored over one of another brand, two brands joined by a branch
or given one name of a callee's or a struct's, a brand lost or gained -- is
`ErrorBrand`: the remedy is to use the value with its own arena. The one
case of it whose remedy differs is `ErrorBrandLoop`, a brand a loop's pass
minted kept for a later pass or carried out of the loop: the arena belongs
inside the pass, or outside the loop. A key reached through on its own
(dereferenced, a field, a method) is `ErrorKeyAccess`: go through its arena.
A key to a value holding a borrow is `ErrorKeyBorrow`: what an arena holds
outlives every scope. A spelling an invariant lifetime does not take -- `>=`
with one, `==` with an ordinary one, one on a slice or virtual reference, one
in an ordinary one's place or left unnamed in a signature, one a body names
that its signature does not -- is `ErrorLifetimeInvariant`.

A lifetime bound has one code, `ErrorLifetimeBound`, for a bound broken where
it is checked by name and for one where none is built: an argument for a type
parameter bounded by `'static`, or for a parameter `&<Trait + 'static`,
carrying a borrow that is not global; a value returned or stored through a
parameter as a virtual reference bounded by `'a` holding a borrow not known to
last `'a`; a value holding a borrow that is not global made an owning
virtual reference (`Uni[Trait]`), whose bound, unwritten, is `'static`; a
bound on a generic type's parameter, or on a reference that is not virtual.
A bound of a callee's own lifetime is not checked by name at a call: the call carries the argument wherever the bound's lifetime flows, and
a borrow that is too short is the loan walk's `ErrorFrozen`, `ErrorEscape` or
`ErrorCallEscape`, as for any carried loan. A bound on a name that is no type
parameter of the function is `ErrorWhereSubject`, and of a lifetime its
signature does not name `ErrorLifetimeUndeclared`.

A borrow into a value that changes shape, held through a path other references
share, is refused only if something could reshape the value while it is still to
be used, and the something names the code. A call that could reshape a collection (a
list, a string) is `ErrorShapeReshape`; a store through another name that could, the
whole collection or an element that owns something replaced, `ErrorShapeStore` (an
owning reference, `Uni` or `Rc`, is asked the same of a borrow into what it owns: the owner
stored over frees it, so a call whose body stores over one is `ErrorShapeReshape` and
a store over one `ErrorShapeStore`); and
anything that could change which variant an enum holds under a reference narrowed
into one of its variants, call or store, `ErrorVariantReshape`. The three are
separate because the remedies differ: a collection is cured by copying out what is
needed or by a read-only path, and a narrowed reference by ending its use before the
change. A collection's are reported at the change, naming where the borrow is used again;
`ErrorVariantReshape` is reported where the narrowed reference or name is used again,
naming the change, as the narrowing errors below are.

One call's arguments meet the two codes by order. An argument whose value is a borrow
into a collection (`both(s.view(), &mut s)`) freezes it through the later arguments as a
`let` holding it would, so a later `&mut` of it is `ErrorFrozen`, at that argument, with
the message a `let` gets (`... for a call or value still being made, which uses that
borrow`); the `&mut` written first (`both2(&mut s, s.view())`) is an alias loan the view
meets without conflict, and the call is the shape check's `ErrorShapeReshape`.

`ErrorNarrowStale`, `ErrorNarrowLoop` and `ErrorLetElse` are about a name narrowed by a test
(flow typing, [narrow](../nodes/narrow.md)) and the binding that outlives an early exit. A
member only one variant has, named on a name that was narrowed to it and has since been
changed by an assignment, a writable borrow of the whole enum, a swap, a reference stored over
or a branch that did one of these, is `ErrorNarrowStale` (type check); a name narrowed from before
a loop, used in it, that a change later in the loop reaches by the back edge is
`ErrorNarrowLoop`; and the `else` of `let Ok(n) = r else {...};` that can fall through to the
binding is `ErrorLetElse`, reported at the spot inside the `else` where a path goes on and
saying what it lacks. The first two are reported at the use and name the change.

A `parallel each` over a zip of cursors that lend from the same buffer, where the loop
changes what they lend, is `ErrorParSources` (type check, `pareach.c`): two passes could
be given the same part and write it at the same time. A `mut` borrow of a local is an alias
loan, so the loan walk no longer refuses the second cursor as a second borrow of what is
mutably borrowed.

A `parallel each` that changes the items of a source (`mutItems`, `mutArrays`, `mutChunks`, a
`&mut` slice, in the header or inside a zip) lends them only from something exclusive, and one
lent from anything else is `ErrorParRoot` (type check, `parNotExclusive` in `pareach.c`): a
`&mut` or `&` reference (a parameter, a sync method's `self`, a field that is one), an owner that
can be shared (an `Rc`), a global, or a writable cursor held in a variable the check cannot trace
to the call that made it. Such a list could have another name while the passes run: a caller may
pass it twice, so two different `&mut` parameters may be the one buffer, or a zip may read it
beside the writer. A local, a field of one held by value, a `&uni` parameter and the `self` of
an actor's behaviour are exclusive. The message says to take the list as `&uni`.

A field, array element or tuple element that is a `&uni` reference (borrow, slice or virtual
reference), named through a reference on the way to it that is not `uni` (a `&`, a `&mut`, a
virtual reference, an owner of permission `mut`), is `ErrorUniShared` (type check,
`fnCallUniSeen` in `fncall.c`): the access is refused whatever is done with it, because another
name for what holds the field or element could reach the one reference that promised to be unique
([references](../nodes/references.md), "A `&uni` field or element is seen only through `uni` references").
Where the place is in code a generic use instantiated (a `List[&uni App]`, whose methods reach
their elements through `self: &mut`), the error is reported once, at the outermost use, with a
message naming the type argument ("A `&uni` cannot be the type argument of this use: the generic
code it instantiates reaches it, as an element, through a `&mut` reference..."), and not inside the
generic; `fnCallUniUses` remembers the uses already reported.

An `as` from one reference to another whose permission is not the source's or a supertype of it
(`&` as `&mut` or `&uni`, `&imm` as `&mut` or `&uni`, `&mut` as `&uni`) is `ErrorCastPerm` (type
check, `castRefPermCheck` in `cast.c`): between references `as` is only a legal coercion, the
question an implicit coercion asks of the permissions (`permMatches`), and the message names both
permissions and says the cast needs `trust`, which does not lift the refusal yet ([cast](../nodes/cast.md),
"`castTypeCheck`"). A `&` made the `imm` a type declaring `Immutable` defaults to, with no permission written
(`bytes as &str`), is let through for now; the same permission written out
(`as &imm P`, `bytes as &imm str`) is refused. The same code, with its own message, refuses a
change of region that is not to a borrow (`castRefRegionCheck`, asked after the permission): a
borrow made an owner, or one region's owner made another's (`Rc` as `Uni`). A raw pointer made a
reference, and a reference made a pointer, are not asked.

An `as` onto a struct, an enum or a `char` from anything that is not a coercion to it
(a type as itself and a variant as its enum are the coercions) is `ErrorAsTarget` (type check,
`castRecastTargetCheck` in `cast.c`): these values are more than their bits. The message names the
fix, `char.from(x)` for a `char`, a pattern for an enum read as a variant, a constructor or a method
otherwise, and says the cast needs `trust`, which does not lift the refusal yet. A generic `x as T` is refused at
the instance where `T` is one of these ([cast](../nodes/cast.md), "`castTypeCheck`").
The same code refuses a written `as` no coercion would give that makes an owner
(whatever its permission; the widening of a variant's owner to its enum where it
is sound aside), a writing borrow, or a read-only borrow where what is viewed, or
what it is viewed as, holds an owner at any depth (`castRefViewCheck`, asked after
the permission, region and size): an owner releases what it holds as the type it
names, and a store or a copy through the other type could give another view a
value it does not expect. A read-only borrow over types holding no owner is not
refused.

A trait named as a pattern ([cast](../nodes/cast.md), "Trait patterns") has three codes. On an enum, a
trait that no variant complies with matches nothing: `ErrorPatTraitNone` (a method over the whole enum
is no variant's). A trait pattern that binds needs a borrowed reference to build a virtual reference
from, and is written as the trait or `&<Trait`: a matched value, an owner, or a pattern written as a
plain reference `&Trait` is `ErrorPatTraitBind`. Where the matched value is not an enum (a virtual
reference to an open trait, a tagged trait), a trait named as a pattern is `ErrorPatTrait`: only a
closed family can say which of its values comply, and a test of one trait value against another trait
is not built. A downcast of a virtual reference to an open trait names a concrete type that satisfies the
trait; one that does not, or a type that is no struct (`n is i64`), is `ErrorInvType` with a message
saying the value is never one, not that a tag is missing ([cast](../nodes/cast.md), "`castIsTypeCheck`").

An actor's declaration has five codes of its own and borrows three. What its
body may not hold, or a form of it not built (a `pub` field, a static, a
`pub` function without `self`, a `pub fn` method other than `init`, a
behaviour without `self` or named `init` or `final`, a generic behaviour, a
macro, `extern`, a `self` of another kind, an actor with a lifetime parameter, one with a base to
`extends` or an `is` on a condition, an `is` naming something that is not an actor
trait), is `ErrorActorMember` (the last once types are known, `actorCheckIs`);
an actor that says it `is` an actor trait and does not conform is
`ErrorActorTraitConform`, listing what it lacks as a conversion's refusal does; a module declaring one without importing
the `actors` package is `ErrorActorRuntime`; `async` without `fn`,
or `async fn` outside an actor's body, is `ErrorBehaviourWords`, a parse code
of its own because `async` is a keyword that means nothing alone; and `self.m()` on one of the actor's behaviours where there is no
actor to send it to -- the `final`, a state that is not the method's own
`self` -- is `ErrorBehaviourSend`; and the state constructed anywhere but where
the actor is made -- the handle's initializer, and the state's `init` filling
its `self` -- by its fields' names or by an `init`, which would be a state in no
actor, is `ErrorActorStateInit`. (Taking the state's value out through a
method's borrow is `ErrorMoveOut`: the state is always a move type.) A behaviour's or an
initializer's parameter, or a behaviour's returned type, that cannot cross
threads is `ErrorNotSendable`, the thread check's code, whatever finds it --
the parser, for a borrow or the state itself, or `actorCheckAll` after type
check -- and the state's field or synchronous method reached through the
handle is `ErrorNotPublic`, as any private member is. A reference
into a traced region that is not `ActorLocal` (the collector package's `Gc`) made or held
inside an actor -- a state field, a synchronous method's
parameter, an allocation, call or literal in any method's body, `init` and
`final` included -- is `ErrorGcStopgap` (`actorRefuseGc`, from `actorCheckAll`),
as is one made in a `parallel each` (`parallelEachCheckBody`); a reference into an
actor-local region (`ActorGc`) is not. The refusal is the early catch only: it sees
what is written in the actor or the loop, not a helper the actor calls that makes a
`Gc` and drops it, so the collector package also panics at run time at the first `Gc`
made on an actors worker thread (row 993: `workerMain` sets conestd's
`cone_setActorWorker` flag, which `Gc`'s `readEnv` reads once a thread). The message's
reason is that a worker is shared by every actor that runs on it, not that the
collector's state is global (it is `@threadlocal`). A `parallel each` body (or a builder's filter or
`yield`) that names a value from outside, or its item, whose type is not safe to
share across the passes (it holds an `Rc`-like owner or a traced reference) is
`ErrorParReach` (`parCheckReach`; a `&mut` held in it counts, and a closure passed in
is told which variable it borrows or holds); copying one stays `ErrorParCopy`. In a loop
that writes through its source, naming an outside variable whose type could point at
a written item is `ErrorParAlias` (`parCheckOuterAlias`).

An actor trait's declaration has two codes of its own and borrows two. What
its body may not hold, or a form of it not built (a field, a `fn`, a behaviour
with a body, a behaviour that is not `pub` or has no `self`, a generic
one, a static, a macro, a lifetime among its type parameters, an `is`
or a base), is `ErrorActorTraitMember`; an actor's handle converted to the
trait's (an instance's, of a generic trait) where the
actor lacks a behaviour, declares it without `pub` or with other parameter or
returned types is `ErrorActorTraitConform`, naming each. An actor that does not
conform, given to a type parameter bounded by the trait, is `ErrorWhereUnmet`,
as for any bound. A module declaring a
trait without importing `actors` is `ErrorActorRuntime`, and a parameter or a
returned type that cannot cross threads is `ErrorNotSendable`, as an actor's
behaviour's is. The vtable the conversion needs is an ordinary trait's, so an
actor that passes the check and still fails it (a signature the check does not
compare) is that machinery's own diagnostic.

A closure literal ([closure](../nodes/closure.md)) has five: a parameter written
without a type where no signature gives one, or a signature the parameters do not
fit, is `ErrorClosureParm`; paths that give different types where the return type
is not written is `ErrorClosureRet`; a closure that names the variable it is the
value of is `ErrorClosureSelf` (a closure cannot call itself); a closure written
where it cannot be built (a global), in a form it does not take (the short form
with something other than names), or given where a function reference is wanted
while it holds or borrows something is `ErrorClosureForm`; and a literal given to
overloads that cannot choose between it, or none that takes it, is
`ErrorClosureOverload`. On a GPU target two more: a closure in GPU code that
holds, as listed state or as a variable it borrows, a value of a type with an
owning reference, a function reference, a virtual reference or a raw pointer is
`ErrorGpuClosureData`; and one made a function reference, or converted to a
virtual reference, is `ErrorGpuClosureRef`. What else a GPU has none of, written
in GPU code, is one code, `ErrorGpuUnavailable`: a borrow of a function, a
reference made a virtual reference, an allocation, an owning reference type
written, an actor, a `parallel each`, an `await`, and a call of a function
defined elsewhere that is not the C library's math.

A callable behind a reference or an owner has three more: a callable refused for the
permission its `()` takes or the borrow lent (a `()` taking `self: &mut` given to a
`&<fn`, a read-only borrow given to a `&<mut fn`, a `&<mut fn` lent as a `&<fn`, a
generic's `&F` given one that changes) is `ErrorCallablePerm`;
an owner `Uni[fn(sig)]` made of a value that is no callable of its signature (no `()`
of it, or a function of another signature) is `ErrorCallableUse`; and a closure literal
given where a trait is wanted that has not exactly one required method (a method
with a body is a default, and comes with the literal) and no field is
`ErrorClosureTrait`.

A reference to a C-named function (`&fn @c (...)`) and one to a Cone function
(`&fn(...)`) are two types that never convert. One given where the other is wanted
(an initializer, an assignment, an argument, a returned value, a struct's field),
a C-named function's reference given where a callable `&<fn` is wanted, and `@c`
written on a callable are all `ErrorFnRefConv`; the message says which side is which.
A callable given where a signature is wanted whose parameter or result, held by value,
is not one layout with the wanted one's (a variant for its enum, or the reverse) is
`ErrorFnRefByValue`, on every route a callable satisfies a signature by (`fnSigMeets`'
cause, `fnSigLayoutDiff`): a function reference, a callable `&<fn`, an owner `Uni[fn(sig)]`,
a generic's `fn(sig)` constraint, a trait's method (a virtual reference, a generic
bound, `is`) and a module trait's function. The message names the position and both
types, each route in its own words, and says to write a wrapper function (or, for a
method, to write it with the trait's types). A reference to either type recasts, and
is not refused.

The built-in marker `Shareable` has two: an unmet `T is Shareable`, or a value made a
virtual reference marked `+ Shareable` that is not, is `ErrorNotShareable` (the
marker `+ Sendable`, unmet, is `ErrorNotSendable`, the thread check's); and a
`+` in a reference's type followed by anything but `Sendable`, `Shareable` or
`ShapeKeeping`, or marking a reference to a type that is known, is `ErrorMarkUse`
([references](../nodes/references.md), `RefNode.marks`). The third marker, `ShapeKeeping`,
is held by the methods behind the reference rather than by their type: a closure,
struct or plain function made a virtual reference marked `+ ShapeKeeping` whose method
reshapes a shape-changing value (a list, a string) it reaches through a shared mutable
path is `ErrorNotShapeKeeping`, the message naming the call or the store, as is one
that writes through, or lets die, an unmarked virtual reference it holds; a type
declaring `ShapeKeeping` is `ErrorShapeKeepingDeclared` ([flow](../phases/flow.md),
`shapeKeepsVia`). An unmarked call through a virtual reference is still
`ErrorShapeReshape` where a borrow into a collection is held across it, and the
message says the mark would keep the borrow.

A string literal holding a NUL byte (`"ab\x00cd"`) wanted as a `cstr`, which C
would read up to the NUL, is `ErrorCStrNul` ([literals](../nodes/literals.md)).

A parallel reduction (`xs.parallel().sum()`, `fold`, `findFirst`) in a module that
does not import `actors`, `parallel()` asked of a source that cannot be cut (a
chain of iterator adapters, a deque's cursor) or of a number range, and a reduction
asked of a parallel view held in a variable are `ErrorParReduce` ([fncall](../nodes/fncall.md), "The
parallel reductions").

A borrow of part of what a reference parameter points at, stored into what that
same reference points at (`held = buf.view()` in a method taking `self: &mut`, or
into a list there through a call), is `ErrorSelfStore`: the value would hold a
borrow of its own storage, which its owner may change or move after the call
([flow](../phases/flow.md), "Stores through a reference"). A store into a place
of the function's own, or of another parameter, is the other stores' business.

A struct viewed as a trait behind a virtual reference (`&<Trait`, `Uni[Trait]`) whose
method takes a stronger `self` than the trait's method declares (`self: &mut` for
`self: &`, `self: &uni` for `self: &mut`) is `ErrorVtableSelf`; so is a closure literal
that changes state, which needs `self: &mut`, given where a trait is wanted whose
method says `self: &` (under any holder, a generic's `[S: Trait]` included). A struct viewed
as a trait behind a virtual reference that may write (`&<mut`, `&<uni`, `Uni[Trait]`)
whose field has a narrower type than the trait gives it (`Shape.Circle` for `Shape`;
for an enum, any variant's) is `ErrorVtableField`: a store through the trait would leave
a value of another type in the field, so a view that writes sees each field at exactly
the trait's type, and a read-only `&<` still takes the narrower one. An owner held in a
place reached through a reference that only reads, lent as a `&mut` or `&uni`
(a receiver, an argument, an initializer, a `Uni[fn]` called), is `ErrorBadPerm`,
as a written `&mut` of the same place is; so is a `&mut` or `&uni` borrowed
reference held in such a place, used where one that may writes is wanted
(`car.owner.birthday()` through a `car: &Car` holding `owner: &mut Person`), and a
write through it is `ErrorNoMut`.

`await` has five error codes. Where it may not stand -- anywhere
but a behaviour -- is `ErrorAwaitPlace`; on a behaviour that returns nothing,
which sends no reply, it is `ErrorAwaitVoid`, a rule rather than a gap; a
borrow or a place written to its left in the same statement, which the rest of
the statement uses after the seam, that a call or a temporary made rather than
a plain path is `ErrorAwaitLeftCall`, also a rule, its message naming the fix
(bind it to a local first). An `await` on an operation (an `actors.Awaitable`,
an I/O operation) whose answer nothing uses, a statement of its own, is
warned by the rule for every dropped value, `WarnDiscard` (below); 1280 and 3005
are holds. An `await`
on anything but a behaviour's reply, a future, an operation or a value whose type
has an `await` method, which waits for
no answer, is `ErrorAwaitNotFuture`, a rule; a type's `await` method that takes
more than `self` or gives neither an `Awaitable[R]` nor a `Future[T]` is
`ErrorAwaitMethod`, also a rule. `ErrorAwaitNotFuture`'s message also says what the
seam's continuation would carry, which is how the seam's rules are pinned on a
plain function's call; where it stands and is not built is
`ErrorUnbuiltAwait`, whose message says why: in a construct the split does not
reach, or whose record would hold a traced reference. `selfactor` outside an
actor's methods, or in its `final`, is `ErrorSelfActorPlace`; in its `init`
before the state is filled, it is a use through an unfilled `self`,
`ErrorInitSelf`, as `self.m()` there is.

A generator (a function declared `yields`) has four codes, 1350 to 1353. A
`yield` that stands outside a generator's body, or inside an expression, where a
value made before it would have to be kept across the seam, is `ErrorYieldPlace`;
a generator's `return` that takes a value, `ErrorYieldReturn`; a generator of a
form not built -- `inline`, with a `where` clause, without a body, anonymous, with
type parameters that name lifetimes, a method of a trait, of an enum, of an actor
or of a type that declares an invariant lifetime -- `ErrorGenForm`, its message saying
which; a bare method name in a generator method's body, which only `self`
reaches, `ErrorBareMbr`; a lock's guard or a traced reference that would stay in its frame across a
`yield`, or a `yield` standing where a temporary of an enclosing statement is
still to be dropped, `ErrorGenFrame`. A borrow of the generator's own ground held
across a `yield` is the ordinary `ErrorFrozen`, at the `yield`, and a type that
does not fit what it yields the ordinary `ErrorInvType`.

A future (`actors.Future[T]`, what a call of a behaviour returning a T gives
where its value is kept) has one code of its own: the value of a call of a
behaviour returning nothing, kept, is `ErrorFutureVoid`, a rule beside
`ErrorAwaitVoid`: there is no future to keep. A future of a move value awaited
twice is the ordinary `ErrorMove`, and one crossing to an actor whose value
cannot is the thread check's `ErrorNotSendable`.

A GPU target takes four codes, one per remedy, all for what SPIR-V's logical
addressing cannot type. A reference, or a value holding one, chosen at run
time -- by an `if`, by a function's returns, or by a variable used after paths
that gave it different places -- is `ErrorGpuRefChoice`, whatever memory its
choices are in: the remedy is to choose the index or the value. An array or
slice whose elements hold references, indexed by a value known only at run
time, is `ErrorGpuRefIndexed`: the remedy is an array of the values. A global
holding a reference is `ErrorGpuRefGlobal`, and a function calling itself,
directly or through others, `ErrorGpuRecursion`. The first two are the loan
walk's ([Flow Analysis](../phases/flow.md), "GPU targets"); the last two
generation's (`genlGloVar`, `genlGpuCalls`), reported only for a program
nothing earlier refused.

A compute entry point takes five codes, one per thing to fix. Its workgroup
size, not constant integers of at least 1 or past WebGPU's limits (256
invocations, 64 along z), is `ErrorComputeSize`, where the size is written.
`@compute` where no dispatch can run the function by its name (a method, a
generic, an `inline`, intrinsic, `@c` or anonymous function), or on two
functions of one name in a compile, is `ErrorComputeAttr`. Its signature (a
return value; a parameter that is neither core's `Invocation`, a slice nor a
struct by value; `Invocation` twice; more than seven buffers) is
`ErrorComputeSig`, and what a buffer holds, anything but 32-bit numbers and
structs and fixed arrays of them, `ErrorComputeData`, naming the field: both
type check's (`fnDclComputeCheck`), on every target. One compiled for SPIR-V's
OpenCL form is `ErrorComputeTarget`, generation's (`genlComputeEntry`). In a
kernel, an element reached by pointer arithmetic from something that is
neither a buffer parameter nor a fixed array is `ErrorGpuSliceOrigin`,
generation's once everything is inlined (`genlGpuFold`), at the index that
made it.

`?` takes four codes, one per thing to fix, each reported at the `?` by type check
(`propagateLower`): a value that is neither a Result nor an Option, a reference to one
included, is `ErrorQuesOperand`; a function with nowhere for the failure to go (it returns
no Result for a Result or no Option for an Option, the message naming what it returns; a
closure whose return type is read off its returns; a generator, refused by the parser) is
`ErrorQuesReturn`; an error the function's error type cannot take, with no `from` and no
variant holding it, is `ErrorQuesConvert`; and one two variants hold, with no `from` to
choose, is `ErrorQuesAmbiguous`, naming two of them. They are apart because the remedies
are: a different value, a different function, a conversion to declare, and a choice to
make. The `from` that converts is an `overload from` or a plain method named `from` (a
generic one too), and `ErrorQuesConvert` says so, except where the destination has a `from`
and the error is bound to its thread: then it says the error is not Sendable, and why
(AnyError's `from` takes only Sendable errors). A `main` returning a Result prints its
error through core's `Error` where the type satisfies it, else with its `report()` where that
gives text; a type with neither is `ErrorMainResult`, at the return type (`propagateMainResult`).

A `try` block adds two (`propagateTryFinish`, `propagateTrySite`): one wanted as no Result
or Option whose type cannot be read off it, its `?`s failing with different error types
or no `?` in it at all, is `ErrorTryType`, at the `try`, the message asking for the type;
a `?` taking an Option where the block's other `?`s or its wanted type are a Result, or
the reverse, is `ErrorTryMix`, at the `?`, naming `okOr` and `ok()`. A `?` in a try block
whose error the block's error type cannot take, or two of its variants hold, is
`ErrorQuesConvert` or `ErrorQuesAmbiguous`, as in a function, the message naming the try
block.

A dropped value is the one warning that is about use rather than form (`WarnDiscard`,
`discardCheck`, `ir/exp/discard.c`). It is raised at a statement whose value is of a
struct, enum or variant declared `@mustUse` (an enum's marking covers its variants; an
instance of a marked generic struct is marked), or is the answer of an `await` on an
operation (any type but `void`). Core's `Result` is marked in `core.cone`, so it warns
through the attribute, with its own words for a failure unread; an `Option` is not
marked, because a `pop`, `insert` or `remove` that finds nothing is not a failure
unread. The statement is a call, an `await`, a block (a `try`, a loop with a
`break` value) or an `if`; `_ = f();` is an assignment and so none of them, which is
how the reader says the drop is meant. Two places ask: `blockStmtTypeCheck` for every
statement but the last, and `blockTypeCheck` for the last when the block's parser flag
`FlagTailSemi` says it ends in `;` (the parser makes no empty statement of that `;`;
a last line without it is the block's value, and `ErrorTailOpen` refuses one that
nothing uses). A generic's body is checked once for each instance, so a site warns
once (`discardAlreadySaid`), naming the first instance that reached it. A bare
construction (`Ok(9);`, `Token(2);`) is not a call that dropped an answer and is not
warned. It never fails a build: the suite's `compile` and `run` scenarios do fail on
any warning, which is how a new one is noticed.

## The one code with no scenario

`ErrorUnreachable` is reported by `errorUnreachable` and by nothing else. It
means the compiler reached a state it had established cannot happen: not a bad
program, a compiler defect. A source that provoked it would be a bug report
rather than a test case, so it is the one code that lands without a scenario —
deliberately, not by oversight. It reports even inside a trial, whose errors are
otherwise dropped: stopping with nothing said left no way to tell what happened.

Everything about it follows from that. It goes through `errorMsgNode` so a
report carries a source position **and the instantiation trace**, which for a
defect that only appears inside a generic expansion is the only actionable part.
It then exits `ExitGen` — the compiler has just established that its own
invariants do not hold, so anything further it emitted would be guesswork. A
separate exit code was considered and rejected: it would enlarge the `driver`
category's contract for a status nothing can produce.

**Never call it for a condition a source can reach.** That is a missing
diagnostic, and it gets a code and a message of its own, upstream where the rule
lives.

Having no scenario has a cost worth naming: nothing exercises this reporting
path, so a regression in it — the position, the trace, the exit code — would
leave the suite green. [Measuring](measuring.md) carries the recipe for
provoking it by hand, which is the only way to check.

## Suppressing a cascade

One mistake should produce one diagnostic. Two mechanisms:

- **`errorType`**, installed on a node whose error was already reported.
  `itypeMatches` returns `EqMatch` when either side carries it and
  `iexpMultiInfer` drops such a branch, so everything derived from it stays
  quiet. `inodeIsError` is the predicate. See the sentinel section of
  [IR Nodes](../nodes/_index.md).
- **An error-count delta.** `fnDclTypeCheck` records `errors` on entry and
  compares, so "did *this* declaration fail?" is answerable without knowing what
  failed elsewhere. That is what gates the body check and flow analysis, and
  `litFoldConst` uses it the same way: a constant expression whose fold
  reported why it has no value is not reported again as not a constant.

`iexpTypeCheckCoerce` returning success on an untyped operand is the same idea
by a third route: a deliberate lie so one bad subexpression does not provoke a
complaint from every enclosing node.

## Hazards

- **An `assert` is a no-op in the release build.** `NDEBUG` compiles it to
  nothing, and the release build is the only one the test runner uses, so an
  `assert` has never caught anything in a tested configuration. Do not add one
  expecting it to. The twenty-two sites that meant *unreachable* have been
  converted to `errorUnreachable`; the ordinary value asserts have not.
- **Reusing a code makes a scenario unable to tell two conditions apart.** If
  you find yourself picking an existing code because the new condition is
  "close enough", that is the smell.
- **A diagnostic on an injected node without `inodeLexCopy`** points at end of
  file, and the test suite's per-line annotations will not match.
- **`--checktree` reports `ErrorBadTree` on the error path too**, deliberately —
  a phase that reports and returns early is exactly what leaves a node without
  a `vtype`.

## What lives elsewhere

- Asserting a diagnostic in a scenario, and the annotation format: [Test Suite](test-suite.md)
- Finding out what the compiler actually reports: [Measuring](measuring.md)
- The three type sentinels and `newErrorNode`: [IR Nodes](../nodes/_index.md)
- Which codes each phase owns: the "Diagnostics" section of each phase note

`ErrorMetaIf` and `ErrorMetaFact` are the meta layer's `#if` on the facts of the build.
`ErrorMetaIf` is the chain's shape: an `#elif` or `#else` with no `#if` or `#elif`
before it (including one after an `#else`), a `#if` that gives a value with no
`#else`, and a condition's own punctuation missing (`#defined("NAME"`). A block
missing its `{` is `ErrorNoLCurly`, and a branch missing a `;` the ordinary
`ErrorNoSemi`. `ErrorMetaFact` is the condition: a fact outside the closed
vocabulary used as a name or a call, a `.member` the fact lacks (naming the
members it has), a comparison of unlike kinds, `#defined` or `#define` of
something that is not a string literal, `!`, `&&` or `||` of what is not a
bool, a condition that is not a bool, and a fact met outside a condition. A
misspelt `#` word is `ErrorReserved`, from the lexer. Each is reported at the
word it is about, and the rest of the condition is read past so that nothing
follows it.

`ErrorMetaTypeFact` is the `#if` that asks what a type parameter is (`T is Float`,
`T == i32`) where it cannot be decided: in a struct with no type parameters, at a
module's level, in an `extern` block, in an enum's or a trait's braces, around a
static, macro or alias in a generic struct's braces (parser), and about a name that
is no type parameter of the generic it stands in (name resolution, so `#if i32 is
Integer` in an ordinary function). A condition of that kind that names a trait or
a name that does not exist is the ordinary lookup error, and one that is no clause
(`#if T {`) is `ErrorMetaFact`.

`ErrorLitFieldType` is a struct or variant literal's value, given by position or by name,
whose type does not convert to its field's (type check, `typeLitStructCheck`). An actor made
in place converts to an actor trait there as a variable's would (a temporary holds it), but a
string literal is not lent as a temporary to a field, so it is refused; a count of values that does not match the fields is
`ErrorBadArray`.
`ErrorMetaEach`, `ErrorMetaEachPlace`, `ErrorMetaQuota` and `ErrorMetaVar` are `#each` and the meta
variables. `ErrorMetaEach` is the header: no `#name` to bind, no `in`, no list after it (`[..]` of values,
`(..)` of types, or a meta variable that holds one), a list not closed, no block. `ErrorMetaEachPlace` is
a `#each` where this is not built: a module's level, a type's braces, an `extern` block, an expression.
`ErrorMetaQuota` is the pass that went over the step quota, naming its loop. `ErrorMetaVar` is a meta
variable misused: a `let` or a `#each` variable given a new value, a list used as a value, a number built
from something else, a division by zero, a declaration with no value. An error inside a pass is followed
by an uncounted line naming the pass (`... in pass 2 of 3 of this '#each', where #x is 2.5`).

`ErrorMetaFields` and `ErrorMetaFieldsType` are `#each #f in #fields(T)`. `ErrorMetaFields` is the loop or a
description misused where it is read or name-resolved: a header without `(T)`, a `T` that is no type parameter of
the generic it stands in, a bare `#f` (a description is asked `#f.name`/`.type`/`.region`/`.perm`/`.pub` or
spliced `value.#f`), a property that is none, `#f.attrs` (field attributes are not built). `ErrorMetaFieldsType`
is the clone for an instance: `T` is no struct (a number, a reference, an enum, a trait), or `#f.perm` /
`#f.region` is asked of a field with none written. `ErrorMetaFieldsPrivate` is a type with a private field the
reflecting code cannot see and no `@reflect`: refused, naming the type, the field and the opt-in, because a list
without the field would give a serializer or an `equals` a wrong answer with no warning. Both are pointed at the
loop, with the call that made the instance after it. `ErrorMetaLayout` is a layout fact (`#size(T)`, `#align(T)`,
`#f.offset`, `#f.type is Copy` or `is Move`) asked of a type whose layout is still in flight; it names the
by-value cycle where there is one, type by type from the asked type back to it. A `#size` or `#align` without its `(T)` is
`ErrorMetaFields`. `ErrorMetaLayoutConst` is a `#size`, `#align` or `#f.offset` where the front end needs the number
itself, which only the code generator has: the condition of a `#if` (`metaCond`), an array length
(`arrayTypeCheck`) or a `const` initializer (`constDclTypeCheck`); each is refused at that place (`sizeofConstRefused`)
rather than falling to `ErrorMetaFact`, `ErrorBadArray` or `ErrorNotLit`. A larger expression holding one in a `const`
(`#size(T) * 2`) still falls to `ErrorNotLit`.

`ErrorMetaEachArg` and `ErrorMetaEachArgName` are a `#each #f in #fields(T)` among a call's arguments
(`parseHashEachArg`), read at parse: `ErrorMetaEachArg` is a block that is not exactly one `#f: value` (nothing
named, `#f` alone, a second argument, a value that did not read); `ErrorMetaEachArgName` is an argument named by a
written name, which every pass would give. A list loop there is `ErrorMetaEachPlace`. What the loop makes is
checked as written arguments are; a failed expansion marks the call (`FlagEachFailed`) so its missing arguments
are not a second error.

`ErrorInstanceUnrecorded` is an instance of a generic module that declares an `init` or `final` which a package's
include file cannot record in `__uses` (no bare spelling: a type argument that is no number type, or a qualified name;
or made in a submodule's file), so the instance's setup would never run in a program that does not name it. Pointed at
the instance, when the include file is generated. A generic with neither leaves the `// Not recorded` comment.
(`module_generic_pkguse_unspelled`.)
`ErrorMetaGenName` and `ErrorMetaGenClash` are members made from a type's fields (a `#each #f in #fields(T)` in
a generic struct's braces). `ErrorMetaGenName` is read at parse: a `#name(...)` that is not a string literal and
the loop's `#f` in either order, a `#f` or `#name` naming a member outside such a loop, a member in the loop not
named from `#f`, a static, macro or alias in it, a `#if` on a type or a `#each` inside it. `ErrorMetaGenClash` is
the instance: two members of one name, one generated at least, pointed at the template's member and naming the name;
and a written method named like a generated field (`structMethodFieldClash`), pointed at the method and naming the
type argument and the field, after which the instance has no methods.
`ErrorFieldsRebuild` is `ErrorNotPublic`'s case inside a generic instance: a literal that code of the generic gives (a
type argument's value rebuilt from all its fields by a `#each` among the arguments) a value for a private field of a type
declared in another module (one opened with `@reflect`), where `typeLitStructReorder` is not told the literal is private.
It names the field, the type and, in a generic type's method, that type.

`ErrorSetupCycle` (1605) and `ErrorSetupReadsInit` (1606) refuse a module's setups (a `let` global given a value that is
not a constant; `module.md`, "Setups"). The first is setups that read one another round a cycle, directly or through the
module's own functions, reported at the global the round comes back to, with the round spelled out; the second is a
setup that reads a global the module's `init` sets, which holds nothing when the setups run, reported at the setup's
global naming the global read and the function that reads it. `modSetupOrder` reports every one it finds before it
gives up, and the setups' function is built only when none is found.

`ErrorLoopTangled` (1607) is a loop the loan walk would have to walk more than `PathLoopCap` (24) times before the facts
at its head stop changing: one more walk than the longest chain of references copied from one variable to the next, so
a rotation of 24 reference variables. It is reported at the loop by `pwLoopRefuse` and ends the function's loan walk
(`pwRefused`), so no later check judges half-walked state; a loop in a generic function names the instantiation as any
error does. No holder is ever widened to an unknown set, so every check that reads a holder's loans sees the loans it
holds (`lifetime_loop_rotation_*`, `lifetime_loop_rotation_cap_refused`).

`ErrorNotLit` (1015) has one wording for each place a value must be a constant: a global, static or parameter
("Variable may only be initialized with a literal value"), a `const` ("Named constants must be assigned to a constant
value"), a field default ("Field default must be a constant value"), and the local of a block that gives a global its
value no longer (it was refused until Lead #982: `let a: i64 = { let y = f(); y + 1 }`). `varDclTypeCheck` meets that
local at scope 1 with no function round it (a parameter's scope 1 is checked at scope 0); it is no global, a local of the
setup that runs the block, and may be started by any value. Nothing is reported at it: a `var` global's block is reported once, at the
global. A `?` outside any function and any `try` block is `ErrorQuesReturn` alone: `varDclTypeCheck`
reports nothing for the hidden variable holding its operand (`FlagQuesHeld`), since `propagateLower` always refuses that `?`.
A `try` block with no function around it is `ErrorNotLit` at the `try`, once, whatever it holds ("A try block cannot give a
global its value", `blockTypeCheck`): the block holds its value in a local of its own and no setup lifts it, so it takes
the error type and nothing in it is checked.

`ErrorWholeEnumMeth` (1604) is a variant (or the enum) refused behind a virtual reference, where the enum writes a
method the trait requires over the whole enum (`self: &Two`). Such a method has no copy in any variant
(`structIsWholeEnumMethod`), so `structMapVtableImpl` finds none and the conversion fails; `fnSigVrefWholeEnumRefusal`
(reached from `fnSigConvRefusal`, so at an argument, an initializer, a `return` and any other refused coercion) names
the method and says `self: &` makes the variants comply. The rule of what complies is unchanged; only the message is. A requirement with no slot (a private one, or a
default `structMakeVtable` passes by) is satisfied by a whole-enum method, so it is skipped, and a conversion refused for
another reason keeps that reason's message. `fnSigRefusalMsg` reports it at the user's own line, where the outermost
instantiation began: inside `AnyError.from` or `?` the fix is the caller's, not the library body's.

`ErrorConstViaValue` (1620) is a type's `const` named through a value of the type, `v.zero` or `self.zero`, in a method
or outside. A constant belongs to the type (Jon, 22 Sep: a name folds on a type, not on a field), so the lookup of a member
of a value (`fnCallLowerMethodOn`) refuses the `ConstDclTag` it finds, and for a value of an enum's variant the
one the enum declares, and names the form that works, `Vec3.zero`. `ErrorConstPlace` (1621) is a `const` read in the
braces of a trait, where it would be a requirement each implementer satisfies (`parseStructItems`); it is read in full and not added to the type, so the rest of the file is checked.
A `const` with no value is `ErrorNoInit`, one with no name `ErrorNoIdent`, a name the type already has `ErrorDupName`,
and a value that is no constant expression `ErrorNotLit`, as at module level.

`ErrorFieldViaType` (1628) is a field named through its type, `Shade.count` or `Gadget.w`, with no value of the type to
read it from. A field is per instance and has no storage of its own, so the use (`nameUseTypeCheck`) is refused and takes the
error type, and the message names the form that works, `value.field`. It is the mirror of `ErrorConstViaValue`.

`ErrorMetaMixFact` is a `#if` chain in a generic struct's braces or a function body (a
statement or a value) that rests on a fact of the build in one place and on a type in
another (`#if #debug && T is Float`, or `#if T is Float {..} #elif #os == .windows {..}`),
however the build folds it. The include file keeps such a chain whole and each importer
reads the build's facts again for its own build, so a field or method could exist in a
package's object and not in its importer, or a body choose another branch and share a
`static` of another type with it. A type question alone, and a build question in a `#if` of its own around
or inside the chain, are allowed. Pointed at the first type question.

`ErrorInterpBrace` is a brace that breaks the rule of an interpolated string `$"..."`: an open brace
that no close brace closes, a close brace with no open one before it, or braces with nothing between them. A
brace in the text is written `{{` or `}}`. Pointed at the brace.

`ErrorInterpExpr` is the text between an interpolation's braces that is not one expression: something
is left over after the expression (`{a; b}`). Pointed at the first token the expression does not take.

`ErrorGlobalShare` (1626) is a module global that several threads could reach at once, refused
at its declaration once type check has laid out every type: a plain `var` whatever it holds,
unless its type is an atomic value or a lock (or an array, tuple or struct holding one inline,
a struct's `let` fields judged as a `let` global's type is); an enum never is, its tag being
written by a plain `=`. Also a whole-value `=` (or swap) into a plain `var` global, or a part of
one, outside its module's `init`, where the declaration is accepted (`assignGlobalStoreNote`,
judged with the declarations). Or a `let` whose type is not Shareable (a counted owner whose count is not atomic, a traced
reference, a reference that writes through a shared path). `@threadlocal` and `@workgroup`
globals are not judged. A module-level `static` and a static in a struct body are globals and
are judged; a function's static is not. The remedy is a `let` of a Shareable type, a `var` of
an atomic or a lock, `@threadlocal`, or state handed down as a value (`globalShareCheckAll`,
`ir/stmt/vardcl.c`, called from `doAnalysis` after `parallelHelperGlobalsCheckAll`).

`ErrorHeldRecord` is `@heldwrites`, the record a generated include file keeps of a function body it leaves out,
written anywhere but a generated include file (source, a hand-written include file), or without its number. The
compiler writes it (`incRecordHeld`) and reads it only where a module block may be written (`ParseState.generated`).
`@reshapes "T" ...` (row 1196), the types the body reshapes through its package's own globals, is the same error
in the same places (it is also written by the compiler, `shapeReshapeRecord`); an importer's call of such a
function is the ordinary `ErrorShapeReshape` (1339), "'poke' changes the shape of a 'List' through a global".
The same error is a source-written `@arenaheld`, the mark a generated include file puts after `struct` or `enum` on a
type its package allocates into an arena whose death runs code (`incSeedArena`; row 1166). The include record
version (`IncFileRecordStamp`) is 3 since `@reshapes` (2 was `@arenaheld`); a file with an older stamp is `ErrorIncStale`.
`ErrorIncStale` is a generated include file whose banner carries no record version (`IncFileRecordStamp`), written
before the record existed: reported where it is imported (`parseModulePosition`), without a position, saying to
compile the package again. Both: [module](../nodes/module.md), "The held record".

`ErrorWriteCopy` is a writing borrow (`&mut`, `&uni`, or a `&mut self` method call) of the value of an assignment, plain or
compound: the value is a copy of what the target stored, so a write lands on the copy, or for a type that moves corrupts the
target's storage (`(b = Box(Uni(2))).refill()`). Read-only borrows of it stay. Reported in `borrowFlowPlace`
(`ir/exp/borrow.c`), where a borrow's place is an assignment (`flowGivesStored`).

`ErrorTargetAttr` is `@target` on a function it cannot be on (generic, `inline`, intrinsic, anonymous).
`ErrorTargetFeature` is a CPU feature name outside the known list (sse4.1, ssse3, sse4.2, aes, pclmul, sha, fma, avx2,
vpclmulqdq, avx512f) in `@target("...")`, or a `mem.cpuHas` argument that is no string literal naming one.
`ErrorTargetNeeded` is a call of `mem.sha256rnds2`, `sha256msg1` or `sha256msg2` in a function whose `@target` lacks
`sha`, or of `mem.clmul` in one lacking what its vector's width needs (`pclmul` for `Vector[u64, 2]`, `vpclmulqdq` for
`Vector[u64, 4]`, `vpclmulqdq` and `avx512f` for `Vector[u64, 8]`; the message names what is missing,
`intrinsicTargetCheck`), or one compiled for a target that is not x86. `ErrorClmulHalves` is a
`mem.clmul` whose halves are no constant, or not 0x00, 0x01, 0x10 or 0x11 (`intrinsicCallCheck`).
