`BlockNode` is a statement list that is also an expression. A **loop** block is
the same node with `FlagLoop` — there is no loop node, and `while` and `each`
are lowered into one, by the parser, or for an `each` over a source that is not
a numeric range, by type check once it knows the source.

**At a glance.** Built by `parseExprBlock`. Name resolution pushes a scope,
binds a lifetime label, enforces jump placement, and repairs `each`'s
`continue`. Type check builds the loop of an `each` over a source that is not
a range (`FlagEach`) and the test and return of a `?` (`FlagPropagate`), wraps a
`try` block's success and aims its `?`s at it (`FlagTry`), then
folds the block's value paths into one type. Flow
brackets the scope, injects `blockret`, and builds the release list. Generation
creates basic blocks only when it has to.

*Provenance: read from source; the double `blockret`, and the double drop it
caused, were measured.*

## Shape

| Field | Meaning |
| --- | --- |
| `stmts` | ordered statements. **Never NULL** — `--checktree` reports `ErrorBadTree` if it is |
| `lifesym` | the `Name` of a `'label:` annotation, else NULL. The *declaration* side; `BreakRetNode.life` is the use side |
| `tailmark` | the parser's note on the last line, with `FlagTailSemi` or `FlagTailOpen`: the `;` that makes the block's last statement an empty one, or the last line's first token where it has no `;`. Read by `parseTailCheck` as the construct the block stands in is finished, and by a closure's body; nothing after type check reads it |
| `elseblk` | on a loop, the block of its `else` (`blockElseFinish`), which `parseTailCheck` judges with the loop's use |
| `breaks` | the `BreakRetNode`s targeting this block. NULL for a regular block; allocated for a loop; created lazily for an **inline** function's body |
| `vtype` | `unknownType` until the end of type check |
| `flowmark` | where this block's scope starts on the flow stack. Set by `blockFlow` on entry and **valid only while flow is inside the block**; read by a `break` or `continue` naming it, to know how many scopes it is leaving |
| `eachpass` | on a block that is one pass of a `#each` ([Parse](../phases/parse.md), "The meta layer"), which pass of which loop; NULL on any other block. `blockNameRes`, `blockTypeCheck` and `blockFlow` set `errorEachPass` to it while they handle the block, so an error says which pass it was in. Cloning copies the pointer |

| Flag | Means |
| --- | --- |
| `FlagLoop` | a loop block. **Set only by `newLoopBlockNode`** |
| `FlagLoopStep` | the last statement is `each`'s synthesized step |
| `FlagTailSemi`, `FlagTailOpen` | `FlagTailSemi`: the block ends in a `;` after an expression or a statement that ends in a block, so its last statement is an empty one (a `;` delimits statements, and an empty statement has no value). `FlagTailOpen`: the last statement is an expression with no `;` before the `}`. Whether that is right depends on whether the block's value is used ([Parse](../phases/parse.md), "Blocks and statement ends") |
| `FlagKeepTemps` | an operator's rewrite (`fnCallOpAssgn`, `contentsLower`): its statements' temporaries die at its end, not each statement's ([Flow](../phases/flow.md), "Temporaries") |
| `FlagEach` | the outer block of an `each` over a source that is not a numeric range: `blockTypeCheck` checks its first statement, the hidden variable holding the source, then builds the loop (`eachLower`, `ir/exp/each.c`) and clears the flag |
| `FlagPropagate` | the block `x?` is parsed to (`parsePropagate`), holding `x` in a hidden variable, its only statement: `blockTypeCheck` checks that variable, then builds the test and the early return after it (`propagateLower`, `ir/exp/propagate.h`) and clears the flag |
| `FlagTry` | a `try` block (`parseTry`), its `breaks` made by the parser. `blockTypeCheck` holds its last value in a hidden variable and wraps it as the success, and the `?`s inside leave it by `break`s aimed at it (`propagateTryEnter`, `propagateTryFinish`, `ir/exp/propagate.h`). **Kept** through generation, where the block's own value joins its breaks' phi |
| `FlagParallel` | the outer block of a `parallel each`; set with `FlagEach` by the parser and **kept** once `parallelEachLower` has built the loop, for the body's checks and for generation, which outlines the loop. With `FlagParIncl` (a range written `<=`) and `FlagParRange` (a number range, not a source) |
| `FlagLoopElse` | the block a loop leaves through when it has run out: the statements of its `else`, ending in the `break` that carries the loop's value (`blockElseFinish`). Name resolution reads it with the loop *around* the loop it stands in as the innermost one (below) |

## Parse

`parseExprBlock(parse, isloop)` is the single builder. Loop blocks come from
`while` and `each`; everything else — `{…}`, `if` arms, `with`, a function body,
a macro body, and the wrapper blocks pattern-matching builds — is regular.

**`while` and `each` are lowered here, not later.** `while cond {…}` gets
`if !cond { break }` inserted at index 0. `each x in a ..< b by s` (`a ..= b`
runs through `b`) becomes an
outer block holding the range's first value (`first`, a hidden variable), its end
unless the end is a literal (`end`, read once, before the first pass, as the step is), the
loop's **counter** (`counter`, another, no name of the
reader's) and the count of steps taken (`n`), plus a loop block that begins with the guard and the pass's variable,
`let x = counter`, and whose **last statement is the synthesized step**, flagged
`FlagLoopStep`. The guard is `c < b` (`c <= b` for `..=`) going up and `c > b`
(`c >= b`) going down; which way a range goes is the sign of its step, read off
a literal step by the parser, or, for a step that is not a literal, held in a
hidden variable (`by`, evaluated once) whose two signs are held in two more
(`up` and `down`, so the guard is `(up && c < b) || (down && c > b)`; a step of
zero is neither, and runs no pass). With no `by` the range goes up. The variable
is a new one on every pass and cannot be written;
the loop steps its counter, whose uses are bound as the parser builds them, so a
copy of the step carried into an inner loop by a labelled `continue` reaches this
loop's counter whatever the inner loop names. The step is a block of `n += 1`
and a call of a private name on the counter (`eachRangeStepName`), which type check
turns into the operator (`c += s`, `c++`) or, for a float counter, into
`c = first + f64.from(n) * s` (`eachRangeStepLower`): a fractional step is
computed from the first value and the count, never added up. Where stepping
past the bound could wrap the counter around the type's extreme, and so satisfy
the comparison again, that block holds the guard. For an inclusive range without
`by` it is `{ n += 1; if c == b {break}; c++ }`. With `by` it is `{ let prev = c; n += 1; c += s;
if c < prev {break} }`, `>` in place of `<` for a range counting down: a step of
more than one need never land on the bound, and neither the distance to the bound
nor the step's sign may be computed ahead of the step, so the wrap is recognized
afterwards instead — as the counter having moved against the range's direction.
The statements are one block so that the `continue` repair below carries the
guard too, and `prev` is a phantom variable, resolved as the parser builds it, so
that a copy reads its own. The synthesized `break` names the loop's lifetime when
it has one, since a copy of it can land inside an inner loop. The counter has a
name of its own (`-counter`): an assignment to the anonymous name discards its value.

**`each` over anything else is finished by type check.** The parser cannot say
how a loop walks its source, which is the source's type to say, so it builds an
outer block flagged `FlagEach` holding `var hidden = src` and the loop block,
whose leading statements declare the reader's variables with no value and whose
body follows them. Name resolution sees an ordinary pair of nested blocks, and
the variables, the body and every `break`/`continue` in it resolve as for a
`while`. The scopes it counts are the ones the finished loop has, which is why
the loop keeps the body's statements where they are and adds only to its head.

**A header `if`, and the loop's `else`.** A filter, `each p in src if cond {…}`
(`parseEachFilter`, which the header of an `each` entry of `<-` reads with the same call),
becomes `if !cond { continue }` as the first statement of the body after the
pass's variables, built by `parseEachFilterStmt`; for a range the `continue`
carries the step like any other. A trailing `if` on `break`, `continue` or
`return` is the same jump inside an `if` arm (`parseJumpEnd`). The `if` after
a `break` or `return` with no value is the statement's when its condition is
followed by the end of the statement, and an `if` expression's when a block
follows, which `parseIf` decides when `parseJumpValue` has told it to leave the
condition.

An `else` after a loop (`parseLoopElse`) is a block of statements that is
moved into the loop as the arm taken when the loop runs out, and the loop is
then an expression: `blockElseFinish` flags the block `FlagLoopElse` and ends
it with a `break` carrying its last expression (or nil, or nothing when it ends
in a `return`, `break` or `continue`), aimed at the loop it leaves
(`FlagBreakAimed`, which `breakNameRes` keeps). `while cond {…} else {…}` puts it
where `if !cond { break }` goes. An `each` over anything but a range puts it
first among the loop's statements, ahead of the reader's variables so that it
cannot name them, and `eachLower` takes it out to make the exit of the counted
loop or of the cursor's `None` arm. A range has several places it runs out
(the guard, and the steps that stop a counter wrapping or reaching its bound),
and one `else`: they set a hidden flag instead of breaking, and the guard
`if flag || !(guard) {…else…}` leaves at the top of the next pass.

**`parallel each` is parsed as `each` is**, with `FlagParallel` beside `FlagEach`.
`parallel` is an ordinary name (`parallelName`) that `parseExprBlock` takes for the
word only when `each` follows it directly (`lexNextIsWord`), so it stays usable as
a variable, a function or a field. A number range is not rewritten to a counter, as
`each`'s is: its two bounds are held in two hidden variables (`first'`, `last'`),
the block has three statements, and `FlagParIncl` says `..=`. A count down, a
`by` step and an `else` are refused here (`ErrorParSource`, `ErrorParElse`); a
header `if` is the same `continue` statement after the pass's variable. As an
entry of `<-` it is read by `parseEntry` the same way (`parseParallelEachEntry`),
and the loop ends in a `yield` ("Type check", the parallel builder).

## Name resolution

`blockNameRes`: save `loopblock` and make this block the innermost loop target
if it is one — that is what an unlabelled `break`/`continue` binds to. Push a
scope and a hook table. Hook `lifesym` if it is free; **if it is already bound,
report the duplicate and do not hook**, so an inner `break 'x` silently reaches
the outer block.

**A loop's `else` is read as outside the loop.** An `else` is written after the
loop, so its `break` and `continue` are the enclosing loop's, though it stands
inside the loop it is the exit of. `blockNameRes` keeps `outerloop`, the loop
around the innermost, and walks a `FlagLoopElse` block with it as the innermost
(`loopblock`). Its variables are in the loop's scope depth, which is what the
borrow-lifetime checks count, and it is placed ahead of the pass's variables, so
the pass's variables are not in view.

**Placement rule.** `return` may only be last; `break` and `continue` may be
last, or one before last when `FlagLoopStep` allows for the step. `return` gets
no such allowance — it would leave the step as unreachable code. `ErrorRetNotLast`.

**`blockContinueStep` repairs `each`.** After the statement walk, if a
`continue` targets a `FlagLoopStep` loop, the loop's trailing step is **cloned**
and inserted ahead of the jump, then re-resolved. Cloned rather than shared,
because a node reachable twice is type checked twice and lowering is not
idempotent. Timing is load-bearing: after the walk so `continue` targets are
known. (The step names the loop's counter by a pre-resolved use, so the copy
needs no hooked name.)

## Type check

**`FlagPropagate`: a `?` is built here, from what it is given.** As for
`FlagEach` below, `blockTypeCheck` checks the first statement, the hidden
variable holding `x`, and `propagateLower` appends the match the reader would
have written: `if -held is Ok { let -ok = [Ok]-held; -ok } else if -held is
Err { let -err = [Err]-held; return Err(conv(-err)) }` (Some and None for
an Option), with every name bound to its declaration. The arm that returns gives
the `if` no value, so the block's value is what `Ok` holds; `ifExhaustCheck`
makes the last test the `else`. Where `?` is refused, the block ends in an error
node typed as what `Ok` holds, so nothing that uses it reports again.

**`FlagTry`: a `try` block catches its `?`s.** Before its statements,
`propagateTryEnter` takes the type expected of it, when that is a Result or an
Option, as its type, moves its last expression into a hidden variable
(`let -tryval = last`, typed as the success that type holds) and appends a
placeholder as the last statement (a body ending in `;` or a declaration gets
the placeholder alone, a nil success; one ending in a jump gets none), and
pushes the block on a stack of try blocks keyed by the function being checked.
A `?` checked while the top of that stack is of the same function (a closure's
`?` is the closure's) ends its failure's arm in a `break` aimed at the block
(`FlagBreakAimed`, joined to `breaks` by `breakTypeCheck`) with a stand-in
value. Once every statement but the last is checked, `propagateTryFinish` pops
the block and knows its type: the context's, or `Result[T, E]` / `Option[T]`
instantiated from the first `?`'s operand with `T` the hidden variable's type
(void for a nil success). It gives each break its value, `Err(conv(-err))` or
`None`, converting as `?` in a function does, and the placeholder becomes
`Ok(-tryval)` (or `Some`, or `Ok(nil)`). The last statement and the breaks are
then checked against that type, as any block's are against the type expected of
it, so the block's type is that type even where its value is thrown away. A type
it cannot have (`ErrorTryType`) makes every path an error node and the type the
error type. `break` and `continue` written in the body are untouched: name
resolution binds them to loops, and a try block is none. A try block with no
function around it (a global's value, a field's default) is refused at the start
of `blockTypeCheck` (`ErrorNotLit`), takes the error type, and nothing in it is
checked. A loop there is checked as any: `blockTypeCheck` compares a block's
breaks with the function body's block only when there is a function.

**`FlagEach`: the loop is built here, from the source's type.** Before any
statement is checked, `blockTypeCheck` checks the block's first statement, the
hidden variable `var hidden = src` (`blockStmtTypeCheck`, so the source is
lowered once and a temporary it extends is hoisted as any initializer's is),
and `eachLower` reads what the checked source is and rewrites the block's
statements; the loop below then checks them as built. By the source's type:

- **an array, or a reference to one, a slice, or a type that lends an array it
  holds** (a list, `structLentBody`): a counted loop over the slice, `var i = 0`
  and `loop { if i >= s.len {break}; let x = &s[i]; i++; ...body }` (for a written
  borrow; a plain source copies, below), the slice
  being the array lent as one, the source itself, or the lending method's
  result (`list.view()`). No cursor is made, and the loop is the one a `while` over the
  list's indexes optimizes to. A list's `iter()` is not called: its cursor gives
  an Option each pass, whose null test on a pointer the optimizer cannot know is
  not null blocks the loop's vectorization. A slice that is mutable (what
  `mutItems()` answers) lends each element as `&mut s[i]`; any other as `&s[i]`.
  A source *written* as a borrow with a permission that writes, `&mut src` or
  `&uni src` (`eachWrittenPerm`, in `each`, `parallel each` and `<- each` alike),
  lends each element with that permission: an array's slice is borrowed with it,
  and a list lends `viewMut()` or `viewUni()` in place of `view()`. A type
  walked through its `iter` (Deque, Set, Dict) lends items to be read, and a
  permission written on it is `ErrorEachBorrowPerm`. A `&mut` variable or
  parameter that is itself the source is no written borrow and is walked as the
  reference it is.

  **A plain source** (not a written borrow, `unwritten` in `eachLower`) hands out
  each item as `let x = item` would, decided by the item type (`itypeIsMove`):
  - an item that copies is copied: the loop is the same counted loop, each variable
    `s[i]` itself in place of `&s[i]`, and the source stays (frozen for the loop, as
    ever). A Deque, Set, Dict or OrderedDict, whose `iter()` lends `&T` or
    `(&K, &V)`, has each item read through (`*item`, or a tuple of the reads for
    one variable over a pair);
  - an item that moves is taken out, which consumes the source: it is moved into the
    hidden variable (the place is not used) and the loop walks the type's `drain()`,
    a cursor that moves each item out and finalizes the ones a `break` leaves
    (`List`, `Deque`, `Set`, `Dict`, `OrderedDict`). The variable the source named is
    recorded (`eachMarkMoved`), so a later use is the move error saying to write
    `'each x in &name'` (`nameuseFlow`). Several variables over a pair that moves are
    its elements moved out by the assignment `k, v = item`, as `let k, v = f()` does
    (`eachBindVars`);
  - what cannot be consumed, a source behind a borrow (a reference, a slice, a field
    reached through one: `iexpPathThroughBorrow`), is `ErrorEachBehindBorrow`, naming
    the borrow to write, `&l` or `&*r`; an owned fixed array of items that move has
    no cursor yet, `ErrorEachNoDrain`. A `parallel each` (`eachParallelKind`) copies
    items that copy and refuses items that move, behind a borrow or not.

  A cursor, a type's own `iter()` and a written borrow hand out what their cursor
  lends, as before.
- **core's `ArrayIter` or `ArrayIndexed`, a value made for the loop** (not a
  place, not behind a reference; `iter()` with one variable, `indexed()` with
  two, `eachIsCore`): the same counted loop, over the slice the cursor holds and
  from the position it holds (`var i = cursor.pos`), so a cursor made by the loop
  is no cursor in the code. With `indexed()` the first variable is a copy of `i`
  and the second the element's borrow. A cursor kept in a variable, or taken
  whole by one variable of `indexed()`, is walked through its `next`.
- **core's `ArrayMutItems` or `MutItemsIndexed`, a value made for the loop**
  (`mutItems()` with one variable, its `indexed()` with two): the same counted
  loop as `ArrayIter` and `ArrayIndexed`, lending `&mut s[i]` where those lend
  `&s[i]`. What is lent is what the cursor's own `next` lends, and a bare
  `indexed()` lends `&` on any slice, a `&mut` one too: the meaning comes from the
  library's types, the loop only being faster. `chunks(n)` and `mutChunks(n)` give
  `ArrayChunks` and `ArrayMutChunks` (and `ChunksIndexed`, `MutChunksIndexed`
  from their `indexed()`), cursors with a `next`, which `each` walks through it.
  `ArrayUniItems` (`uniItems()`) gets the same counted loop as `ArrayMutItems`,
  lending `&uni s[i]`; `ArrayUniChunks` is walked through `next`, as
  `ArrayMutChunks` is.
- **a type with `next`**: the cursor is the source as it is. A place named
  again without evaluating anything (`eachStablePlace`: a variable, a field of
  one, a dereference of one) is advanced where it stands, so a cursor left part
  way by a `break` is finished by the next loop; another place is borrowed once;
  a value is held in the hidden variable.
- **a type with `iter` and no `next`**: `var cursor = src.iter()`, the source
  held first unless it is a place.

Each pass of a cursor loop declares its variable from the item:
`let x = match cursor.next() { case let Some(s) { s } case is None {
break; } }`, built as `match` is desugared (`eachNextItem`), the `break`
joined to the loop as it is built. Two or more variables take the item through
a variable of the pass's own, `let -item = ...; let k = -item.0; let v =
-item.1`. The pass's binding of the `Some` has a name no reader can write
(`-some`), so that a move out of it is marked at the move as a named binding's
is. An item that moves is taken whole by one variable, the binding of the
`Some` moving the Option the loop holds with it (`flowTakesSoleField`, [Flow](../phases/flow.md),
"Moves and counting"); with several variables it would move the elements of a
tuple out one by one, which is refused before the loop is built
(`ErrorEachItem`).

A cursor whose `next` answers core's `GeneratorStep` (a generator that ends with
a value, `eachCheckItem`) is walked the same way, the item being `Yielded` and
anything else leaving the loop. Its `else let end` (`FlagElseEnd`) declares `end`
first in the `else` block, with no value; `eachEndBind` gives it
`Some(v)` where the step is `Ended`, else `None`. On any other source `else let`
is refused (`ErrorEachEnd`). A `break` never reads the end.

A loop's `else` (`FlagLoopElse`, first among the loop's statements) is taken
out first and becomes the block the loop leaves through: the `if i >= len`
arm of a counted loop, the `None` arm of a cursor's match (`eachLeave`). A
cursor's arm is one block deeper than where name resolution counted the block's
variables; the difference makes them look shallower, not deeper, to the
borrow-lifetime checks.

A source is checked once, as the initializer of the hidden variable. Checking an
expression a second time is not idempotent for a call, which type check lowers,
so the lowering uses the node the check left: where the source is a place a
second check leaves alone (`eachRecheckable`), the variable is dropped and the
place is used in its stead; otherwise the variable holds it.

**`FlagParallel`: a `parallel each` is built by `parallelEachLower`**
(`ir/exp/pareach.c`), called in `eachLower`'s place from `blockTypeCheck`. A range
checks its two bounds first (`parallelEachBoundsFirst`: the one that is not an
untyped literal, so that the other takes its type, `parallelEachBoundType`). The
source must be a number range of whole numbers no wider than a usize, an array,
a slice, a type that lends an array, or core's `ArrayChunks` / `ArrayMutChunks`
(below); anything else (a cursor, a type with its
own `len` and `split`) is refused with the reason (`ErrorParSource`; an adapter
step of core's, `IterMap`, `IterFilter`, `IterTake` or `IterSkip`, gets a message that
names the chain and says to move its work into the loop's header and `yield`,
`parSourceError`), as is a
module that does not import `actors`, whose `parallelEach` runs the loop, and a
generator (`ErrorParRuntime`). Written directly in an actor's behaviour (and not in
another parallel each's body: `parInBody`, per function), the loop is followed by
a statement cutting the behaviour there, an `AwaitNode` with `par` set
(`awaitParNew`), and the body may read no borrow held in a variable but `self`, nor
the loop walk an array lying in the frame (`ErrorParFrame`, `parCheckFrame`,
`parMayBeFrame`); the parser notes a method holding a `parallel each` as holding an
`await`, so its actor has a pending table. A synchronous method of an actor runs
the loop where it stands. The control rules (`break`, `return`, `await`,
a `continue` of an outer loop: `ErrorParControl`) are checked on the body as
written, before it is built, by a walk (`parWalk`). The loop built is `each`'s counted loop over an index
range, the statements

```
[source held and lent as a slice, or the range's bounds]
let lo' = 0;  let hi' = s.len;  var k' = lo';
loop { if k' >= hi' {break}; let x = &s[k'] (or first + T.from(k')); k'++; ...body }
```

whose hidden variables carry names no source can spell, so generation finds the
parts by name wherever `blockHoist` puts a temporary. `k'` and the loop are the
*piece* generation outlines ([Generation](../phases/generation.md), "A parallel
each"); `lo'` and `hi'` before them are the range of passes, a range's count
worked out there. Once the body is checked, `parallelEachCheckBody` refuses a
write to anything declared outside the loop (`ErrorParWrite`): an assignment, a
swap, or a borrow that may write, whose place is rooted in a variable that is not
the loop's own or the body's, through fields, elements and references, but not
through a raw pointer (the loop trusts its writer). A `&mut` handed on as it
stands, with no borrow written (`l.mutItems()` on a `&mut List` parameter, `bump(l)`),
has no borrow node to see, so `parCheckLentArgs` looks at the calls: an argument that is a
`&mut` place rooted outside the loop, to a parameter that is a `&mut`, is the same
`ErrorParWrite` (a place `parCheckAlias` already refused is not reported twice; the
actor's allocator is `ErrorActorGcPiece`'s). A call whose callee's body the compiler
can read (`siVisible`) is noted (`parNoteHelperCalls`), and once every body is checked
(`parallelHelperGlobalsCheckAll`, after type check in `conec.c`) the bodies it reaches are
read, each once: one that assigns to or swaps a place of a shared `var` global, or lends
one for writing (a method that changes it, a `&mut` of it), makes the call the same
`ErrorParWrite`, naming the global and the function that writes it. A `@threadlocal` or
`@workgroup` global is not shared; a borrow made a raw pointer on the spot is an address and
no write. What is not followed writes nothing as far as this check can tell: a virtual
call, a call of a function value, an `extern` function and a function of another package
(its body is not in this compile), and a write through a raw pointer. The loop is the block's last
statement, so type check has made it the value of a `blockret` (`parLoopOf`
looks through it).

It also refuses a **copy** that writes shared state without atomics
(`ErrorParCopy`, `parCheckCopies`): a place read as a value (not lent, not the
object of a further access) whose type holds a counted owner whose region is not
`ThreadSafe` (`Rc`) or a traced reference (`parHoldsPlainCount`, through fields,
variants, tuples and arrays; an `Arc` and a move owner do not count) and that is
not the pass's own (`parPlaceIsOwn`: a variable declared in the loop, or a part
of one held inline, not reached through a reference or an index). A copy inside
a function the body calls is not seen, which is why the body may not hand it
anything that could be copied:

A body may not **reach** a value that is not safe to share (`ErrorParReach`,
`parCheckReach`, over the loop: its source's item variable, filter, body and
`yield`). The property is the built-in marker `Shareable`, the sibling of
`Sendable` and Rust's `Sync` (`itypeNotShareableWhy`, [references](references.md)):
a type is not Shareable when a field, variant, element, borrow's or
owner's pointee reaches a reference `refCountsPlain` says counts without
atomics (an aliasable owner of a region not declaring `ThreadSafe`, or a traced
region) or `refWritesShared` says writes through a path others share (`&mut`,
`Arc[mut, T]`), by a region's declarations and never a name. Any name use of a
variable declared outside the loop, a global or a parameter of that type is
refused, except the places `parCheckCopies` already refused (no double report)
and the lowering's hidden variables; a variable the loop declares is its own,
except the item, a borrow into the source (`nodesGet(loop->stmts, 1)`), which is
judged without the `&mut` rule (no other pass reaches it). A name that is itself a
borrow (`self`, a `&mut` parameter) is read through as a `&`: what it reaches is
judged, not its own permission, since `parCheckWrites` refuses the body's writes
through it (a virtual reference is not peeled: unmarked, it is the culprit itself,
`+ Shareable` or `+ Sendable` vouches). A raw
pointer of a type that is not generic is trusted and nothing behind it is
followed; an instance of a generic type is not safe when any type argument is not
(`itypeInstanceTypeArgs`), so `List[Rc[...]]`, which keeps its
block behind a pointer, is found by its argument. The message differs for a root
that is a counted or traced owner itself (`parIsCountedItself`: borrow its contents
before the loop), one that holds it (copy what the loop needs into a local), one
that holds a `&mut`, one that is or holds an unmarked virtual reference, and a closure passed in, where it names the variable the
closure borrows or holds (`genericClosureNotShareableCap`) and what to list.

A loop that **writes through its source** also refuses an outside variable whose
type could point at a written item (`ErrorParAlias`, `parCheckOuterAlias`, run where
the `parCheckAlias` of the place the items are lent from is). What is written is read
from the source's cursor types (`parWrittenElems`: the one type argument of core's
`ArrayMutChunks`, `ArrayMutItems`, `MutItemsIndexed`, through `MutChunksIndexed`, the
zips and their `indexed()`, or a `&mut` slice itself), never a method's name. The set
is the element and what it holds inline (`parInlineTypes`), all of it however deep and
however many types that is; `parHoldsPlainCount` and `parReachesWritten` likewise walk all
of a type, remembering every struct they have been into (`ItypeSeen`). The check is **by the path
read**: `parCheckOuterAlias` takes the outermost place node (field, index, dereference,
borrow of one; `parPlaceChain`) rooted at an outside variable and `parPlaceReaches`
walks it from the root. A reference crossed (an object whose type is a reference, auto
dereferenced or not) makes the rest *behind*, and refuses if what it points at (a struct,
the item) is a type of the set; an index refuses when it is behind and the element's type
is in the set; a raw pointer ends the walk, trusted. What the place finally holds is
judged whole (`parReachesWritten`): a type of the set as the pointee of a reference or an
element or type argument of a collection reached behind one (`elemlike`), searching fields
and variants for more, and not counting a type argument the struct also holds by value
(an `Atomic`'s). A scalar field read (`self.scale`) is neither a container nor an
element, so is free. A bare name, or a variable named inside a call in the chain, is a path
of one, judged whole. A place `parCheckAlias` refused, or any part of one, is skipped (no
double report).

When the variable is a closure passed to a generic that runs the loop (its type, or the
pointee, is a hidden struct `closureOfStruct` knows), the message names the closure's
borrowed capture that reaches a written type (`ClosureCap`, `!state`) and the fix: a value
copies in by the state list (`[scale]`); a captured reference or collection that could be the
buffer written cannot be copied that way, so it is told to be handed as a value made before the
loop. The closure's state entries are values of its own and reach nothing; a hand-written
struct with a value field is the same.

A **traced reference made** in the loop is refused whole (`ErrorGcStopgap`,
`gcRefuseVisit`, over the block with the loop's source, filter and `yield`): an
allocation, a call or a type literal whose type `itypeHoldsCollected` says holds
a reference into a traced region that is not `ActorLocal` (such a reference, or a
tuple, array, struct or enum holding one inline, through owners and
`GcTraceElements`; it does not look behind a borrow or a pointer). A copy of a
place is not a new reference, so one from outside is only `ErrorParCopy` and one
the pass made is refused where it was made. A reference into an actor-local region
(the `actors` package's `ActorGc`) is read in the passes if it is read-only
(`refCountsPlain` is false for it and `refWritesShared` is false for `imm`, so it
is Shareable; a `mut` one is `ErrorParReach` like any `&mut`, and so is the `self`
of a state that holds one), and **allocating in it is refused**
(`ErrorActorGcPiece`, `gcPieceVisit`): a call of the actor's generated
`allocRegion` (which `new self[T]` is) or a direct allocation of an actor-local
region. A body is checked more than once at times (silently, to see what it does),
so a report is made only when the check is not silent, and `gcPieceCheckBody` asks
every loop of an actor's method again once type check has finished (`actorRefuseGc`).

A mutable slice as the source (what `mutItems()` gives, or a `&mut` slice) lends
each item mutably, as `eachLower` does, so a pass changes its own item through its
variable, and the items are disjoint. `&mut` is shared in Cone, so nothing else
stops the body reading the same list under its own name while another pass changes
an item: the hidden slice is then named `sm'` (not `s'`), and `parallelEachCheckBody`
refuses a body that names the place the slice was lent from (`parPathOf`: the
variable and the fields named from it, through references and a method's receiver,
and any place that is that place, or inside it, or holds it) as well
(`ErrorParWrite`).

The place the items are lent from must also be **exclusive** (`ErrorParRoot`,
`parNotExclusive`, run on the `place` that `parLentPaths` records for each writable source,
a source of a zip included; a read-only source is not judged): `&mut` is one of several
names for a list, so a loop that changes items lent through one cannot know that nothing
else (a caller passing the list twice, a zip reading it beside the writer, another thread)
names the list while its passes run. The walk goes from the source down the receivers of
calls, fields, elements, borrows and dereferences to the variable at the root, and refuses
a root that is a global, a reference that is not `&uni` (`parRefWhy`: a `&mut`, a `&`, an
owner that can be shared), or any field or element on the way that is itself such a
reference. A local, a field of one held by value, a `&uni` parameter, and the `self` of an
actor's behaviour pass: `parSelfIsBehaviour` is set from `actorOfBehaviour` for a loop
written directly in a behaviour (`parBodiesIn` counts one), whose `self` is the one name
for the state because the behaviour runs alone on its actor and its parameters cannot be
borrows; a sync method's `&mut self` is refused. A cursor held in a variable is followed to
the call that made it when the variable is `let` and has its value (`var->value` is judged
as if written in the header); a `var` one, a parameter, or a field holding a cursor has no
origin to follow and is refused (`parCursorWhy`), so a writable cursor named as a source
must be built in the loop's header or in a `let` variable.

**Cursors in a `parallel each`** (`parCursorOf`). A source of core's cursor types
(`ArrayChunks`, `ArrayMutChunks`, `ArrayMutItems`, and the `ArrayIndexed`,
`ChunksIndexed`, `MutChunksIndexed`, `MutItemsIndexed` their `indexed()` and an
array's give) is not cut into index ranges of elements: the cursor is held in the
hidden variable (named `s'`, or `sm'` for the ones that lend `&mut`, so that the
alias check above applies), the range is `[0, c.len())` and the item `c.at(k')`
(for a chunk a slice of its run that no other pass reaches). The compiler never
recognises a method by name: what is lent, `&` or `&mut`, is what the cursor's own
types say, so a bare `indexed()` lends `&` on any slice and `mutItems().indexed()`
`&mut`. An indexed cursor takes two variables (any other source one,
`ErrorParSource` otherwise) and its `at(k)` gives the position and the item as a
tuple, which the loop unpacks: `let pair' = c.at(k'); let i = pair'.0; let x =
pair'.1; k'++`. The position is the cursor's own count plus `k'`, so it is global
whichever piece runs it. A write through the pass's own run or item is its own;
naming the buffer the cursor comes from is refused as for `mutItems()`. A cursor
kept in a variable is held by copy and walked the same way; its items count from
the first it has yet to give. A header `if` needs nothing of its own: it is
`eachLower`'s `continue` statement after the pass's variable, ahead of which the
loop's step is inserted.

`ArrayUniItems` and `ArrayUniChunks` (`parUniCursorOf`) have no `len` or `at`, so
the loop walks the slice the held cursor keeps, from its `pos`: item `k'` is
`&uni items[pos + k']`, and run `k'` is the `&uni` slice from `pos + k' * size` for
`size` elements, cut short at the end, with `(len - pos + size - 1) / size` runs.
Those fields are private to core; `FlagCursorField` on the compiler's own field
reads admits them. The alias and exclusive-source checks treat the two as they do
`ArrayMutItems` and `ArrayMutChunks`.

A **zip** of cursors (core's `Zip` and, from its `indexed()`, `ZipIndexed`; with a
third source from `Zip`'s own `zip`, the flat-triple `Zip3` and its `Zip3Indexed`) is
one of these cursors: it takes two variables (three for `ZipIndexed` and `Zip3`, four
for `Zip3Indexed`, the position first), unpacked from the tuple its `at` gives. The
three-way zip is a struct of its own, not a `Zip` of a `Zip`, so that its item is
one flat tuple that three variables unpack; its `len` is the shortest's and its
`split` cuts all three at one place. It has `len` (the shorter's), `at`
and `split` only where both sources do (`where I is RandomAccess[A] && J is
RandomAccess[B]`; the core traits `RandomAccess` and `ParallelIterable`, satisfied by
the methods), so a zip with a source that cannot be cut or walked by position has
no `len` or `at`, and `parallelEachLower` refuses it with that reason
(`ErrorParSource`). The zip lends `&mut` if either source does (`parCursorOf` reads
its field types, never a method's name), and the checks that look at where the items
are lent from look at every source: for a call, the alias check takes the path of
each argument that holds a borrow (`parLentPaths`, `itypeCarriesBorrow`, never a
function's name), and the behaviour's frame check refuses a local in any
(`parMayBeFrame`).

**The parallel builder**, `xs <- parallel each x in src [if c] yield v`, is an
each entry of `<-` (`parseParallelEachEntry` sets the flag `parseEachLoop` reads
for a statement) whose loop ends in the `YieldEntryTag` entry; `contentsEach`
gives that yield the receiver (`-recv`) as for any each entry. `parallelEachLower`
finds it (`parBuilderYield`: a yield with a receiver among the loop's own
statements, so one in a nested loop is that loop's) and, after checking that the
receiver's type declares `pieceBag`, `emptyPiece`, `depositPiece` and `joinPieces`
(a `List` does: anything else is `ErrorParBuilder`, which is also how a dictionary
is refused) and that the function is not an actor's method (`ErrorParRuntime`),
builds the statements around the loop (`parBuilderLower`):

```
var bag' = (*recv).pieceBag();                       // before k': the caller's
var k' = lo';                                        // from here, the piece's
var list' = (*recv).emptyPiece();                    //   the piece's own list, a local
let piece' = &mut list';                             //   what the yield appends through
loop { if k' >= hi' { (*recv).depositPiece(&mut bag', lo', list'); break }; ... *piece' <- v }
(*recv).joinPieces(&mut bag')                        // after the loop: the caller's
```

The yield's receiver is switched to `piece'` before the loop is checked, so
`yieldEntryLower` appends to the piece's list. The list is a local of the piece, not
a borrow got from a call, because the shape-changing check refuses an append through
a reference it cannot tell from the reference the source is read through (a
parameter's list) while that borrow lives; a local and a borrow of it, as a plain
each entry's receiver is, it can. The piece gives the list up by moving it into
`depositPiece` at the loop's one exit, so the caller's block end, which would
otherwise release a variable that lives in another function, has nothing to
release (flow sees it moved). The bag is a stack pushed with an atomic
compare-and-swap; `joinPieces` sorts it by where each piece began (`lo'`),
moves each list's values onto the end of the receiver and frees the nodes. The
bag, the list and the borrow carry names no source can spell (`bag'`, `list'`,
`piece'`). The walk of the control rules (`parWalk`) reads a yield's value and
key, so a `break`, `return` or `await` in them is refused as in a body.

Every statement but the last is checked with `noCareType`. A nested plain block
may not end in `break`/`continue` (`blockNoBreak`) — `if` arms are exempt,
because they are reached through `ifTypeCheck`.

**A statement declaring a local may grow hidden locals before it.** Each
declaration is checked between `varDclExtendBegin` and `varDclExtendEnd`
(`blockStmtTypeCheck`): a temporary its initializer extends, Rust's way,
becomes a hidden local of this block ([VarDcl](vardcl.md), "Temporaries an
initializer extends"), handed back in the order they run. They are inserted
just before the statement once the whole block is checked (`blockHoist`), the
last thing before either return, since the checks after the statement loop
still hold pointers into the statement list. The other hidden local that way is a
pattern binding's (`-bound`, [cast](cast.md), `castBindProject`), which `blockHoist`
tells from a statement by its name as it tells a temporary's.

The last statement splits:

- **Loop block**: may not end in `break`/`continue`/`return`; checked with
  `noCareType`; no breaks at all is `WarnLoop`. **Nothing is injected.**
- **Regular block ending in an expression**: that expression is checked
  against `expectType`, then is a value path. **Nothing is injected** —
  unless it is a call returning `Never` (`fnCallIsNever`), which does not
  return and so gives the block no value: it becomes the expression of a
  `return` put in its place, joined to the function (`returnJoinFn`) without
  being checked again, and the block ends in a jump. Every later pass already
  knows a path ends at a `return`, and generation ends this one with
  `unreachable` ([return](return.md)).
- **Regular block ending in a jump**: checked, nothing injected.
- **Anything else** (empty, or ending in a declaration or a type name): `blockret
  nil` is appended, and it is a value path. The `nil` takes the position of the
  last statement (of the block, when it is empty), so a refusal of the value it
  stands for points at the source.

Then every registered break is folded in — except for the function's own body
block, where `returnTypeCheck` already coerced returns against the signature.
The fold loop uses a manual index because `breaks` can grow while iterating.

Once the statements are checked, and under `--warn-unused-var` only, each
`VarDclTag` statement with `userlocal` set whose `nuses <= nwrites` is warned
`WarnUnusedVar`: nothing read it. It runs after the loop, so every use in the
block, closures and nested blocks included, has been counted.

`vtype` is `expectType` when one was given, else the inferred type. **A function
body is checked with `noCareType`**, so its `vtype` is `unknownType` — except an
**inline** function's, which `fnDclTypeCheck` then sets to the signature's return
type. That body is generated in each caller as a block whose returns are its
breaks, so with more than one return it is a phi block, and the phi takes its
type from `vtype`: at `unknownType` `genlBlock` would build no phi, and the call
would have no value.

## Flow

`blockFlow` brackets the scope and, on entering scope 2 — the function body —
adds the signature's parameters to the variable stack.

**`blockret` is injected here too, and this is the second of two sites.** If the
last node is neither a jump nor a `blockret`, flow wraps it (if it is an
expression) or appends `blockret nil`. So: a loop block gets its `blockret`
**only** from flow, and so does a regular block ending in an expression.
`blockTypeCheck` handles only the third case, and flow keeps the `blockret` it
made. Looking in one place misses two.

The final node's value expression is walked, and its `dealias` built after —
`return` unwinds from position 0, the whole function; `blockret` unwinds this
block; a `break` or `continue` unwinds from where it stands down to its target
block's `flowmark`. **That order is what makes a tail call correct**: the walk
is what marks a variable moved, so a local handed to a call in final position is
known to have left the scope before the list that would release it is built.

**A block that throws its value away hands nothing back** (`blockDiscards`): a
loop block, whose final expression loops back, and a block typed with no value
— a statement's, a branch of an `if` that is a statement — but not a
function's own block, typed with none whatever it returns, unless the function
returns nothing. Its final expression is a statement's: a temporary there is
wrapped as one thrown away, and a local it names is no result, so the release
list does not exempt it (`flowresult` is NULL). `if c { let x = mk(); x; }`
finalizes `x` at the branch's end.


## Generation

**Basic blocks are created only when needed**: `isPhiBlk = isLoop || breaks > 1`,
or, for a `try` block, any break: its own last value is one more path to its end.
A regular block with at most one break emits its statements straight into the
current block. A `try` block's path that reaches its end adds its last value to
the phi (or the slot) and branches to `blockend`, as a break does. A loop gets `loopbeg` and `loopend` and a back-edge; a phi block
gets `blockend` and a `GenBlockState` on a fixed 256-deep stack.

**A phi is built only where the block converges on a value**, and one condition
answers that — `vtype` is neither `VoidTag` nor `UnknownTag` — read once to
allocate the arrays and once to build the phi. `genlBreak` guards on those arrays
existing, while still generating its value for the effects. **Where the value is
a small struct or array, the "phi" is a slot** (`GenBlockState.slot`, from
`genlMergeSlot`): `genlBreak` stores the value into it and the block's end loads
it, because LLVM never splits a phi of an aggregate and a loop carrying one stays
scalar ([Generation](../phases/generation.md), "A small aggregate is merged
through a slot").

A `terminated` flag stops emission after a jump, because an instruction after a
terminator is invalid IR — reachable only in an `each` block, where the step
sits behind the jump the reader wrote last.

**Each statement's temporaries die at its end**, newest first: after its value
and, for a `blockret`, before the `dealias` list (`genlTempsEnd`). A jump
finalizes them, with those of the statements it leaves, before it goes, and the
statement's entries are then dropped ([Generation](../phases/generation.md),
"Temporaries").

## Hazards

- **A regular block must not get two `blockret`s.** `blockTypeCheck` appends one
  for a block not ending in an expression or a jump -- `{}`, `{ let f = mk(); }`
  -- so `blockFlow` treats a final `blockret` as present. It once appended a
  second: the main walk built the first one's `dealias` empty, but the path
  walk records a release at every exit it meets, and the drop walk
  (`dropApplyExit`) rebuilt both lists, so in any function it walks -- one with
  a drop flag, or a behaviour holding an `await` -- a droppable declared last in
  a block was finalized twice, a counted one freed twice (`move_drop_flags`,
  `concurrency_await_split`).
- **A colliding lifetime label is not hooked** after its diagnostic, so an inner
  `break 'x` binds to the outer block.
- **`breakNameRes` accepts any labelled block; `continueNameRes` requires a
  loop** — and they share one message string, so `continue`'s failure says
  "break's lifetime not found".
- **A loop body is walked once by flow**, so anything true only on a second
  iteration is invisible to move and alias accounting.
- **`cloneBlockNode` copies `breaks` shallowly.** A clone made after breaks were
  registered would share break nodes with the original.
- **The block stack is a fixed 256 entries**, and overflow is a hard exit.

## What lives elsewhere

- The four block-ending statements and their `dealias`: [return](return.md)
- Folding value paths into one type, and the re-coercion pass: [Type Check Reasoning](../phases/type-check-reasoning.md), "Unifying branches"
- Scope release lists, and how far a jump unwinds: [Flow Analysis](../phases/flow.md)
- Basic blocks and phis: [Generation](../phases/generation.md)
