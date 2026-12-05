How the compiler stays fast, and which of its design choices exist for that
reason.

This is about `conec`'s own speed. What a *Cone program* costs at runtime is
[the language's cost model](../../../../doc/design/performance.md).

*Provenance: read from source. The timer instrumentation is the way to measure
any claim here.*

These are **stated design commitments with measurements behind them**, not
accidents — made following the same "don't pessimize prematurely" argument the
language itself is built on. The measured result: the front end runs at roughly
250 Kloc/sec, and **LLVM accounts for about 99.3% of total compile time**. A
refactor toward a constraint solver, an immutable IR, or generic-based analysis
layers would contradict a written commitment, so make the case before making the
change.

## Principles

⚠ **Not `[derived]`** — these are stated commitments, per the paragraph above,
and the measurements are on file.

0. **No solvers, and no abstraction layers in semantic analysis.** Type
   inference and borrow checking use cascading conditionals; semantic analysis
   traverses the full IR only three times — flow's path walk goes over again only
   the functions its gates mark, a few in a hundred — and none of it runs through core
   library templates or generics. ▸ **Forbids** a constraint solver, an immutable
   IR and generic-based analysis layers — each would contradict a written
   commitment, so make the case before making the change.
1. **Allocate and never free.** The process is short-lived, so the arena trades
   memory for the absence of ownership bookkeeping.
2. **Compare pointers, not contents.** Names and reference types are interned so
   that equality is an address comparison.
3. **Do each piece of work once, and remember it.** Declarations, generic
   instances and LLVM types are all memoized.
4. **Do only the work demanded.** Type check is demand-driven; an unreferenced
   declaration is still visited, but nothing is analyzed twice.

## The arena

`memAllocBlk` (`shared/memory.c`) is a bump allocator that **never frees, and
returns zeroed memory**. Each arena is `calloc`ed whole and handed out by
bumping, never reused, so every block is still zero when it is returned; a block
bigger than an arena is a `calloc` of its own. The zeroing is the function's
written contract (commit 9b4865f00, "memAllocBlk returns zeroed memory"), and it
costs nothing per allocation: the one `calloc` per arena pays it, and the
operating system's fresh pages are already zero. There is no `free`, no
reference counting of compiler structures, and no destructor anywhere in the
front end.

That is the right trade for a compiler: the process exits when the work is done,
so returning memory buys nothing, and not tracking ownership removes an entire
category of code and bug from every node constructor.

**Its one cost was paid repeatedly, until the zeroing.** While nothing was
zeroed, a field a constructor forgot held arena garbage rather than NULL — which
reads as a plausible pointer rather than crashing at address zero. Several
defects had exactly this shape. Now an unset field reads as zero, so a
forgotten field is NULL or 0, but a constructor still initializes every field
it declares to its real default (`unknownType`, `-1` and the like are not zero):
[IR Nodes](../nodes/_index.md).

## Interning

**Names.** `nametblFind` returns one immovable `Name*` per unique string, in a
djb2-hashed open-addressed table that doubles at 50% load. After the lexer,
**string comparison never happens again** — every name equality in the compiler
is a pointer comparison, including the unqualified name lookup, which is a
single dereference of `Name.node`.

The same table doubles as the scoping mechanism: `Name.node` is the current
binding, so entering a scope plugs values in and leaving restores them. There is
no scope chain to walk. See [Name Resolution](../phases/name-resolution.md).

**Types.** `typetblFind` interns reference types, keyed on `itypeIsRunSame` —
"identical machine representation" rather than identical spelling. Since
permissions are erased at runtime, `&mut i32`, `&ro i32` and `&uni i32` collapse
to **one** entry sharing one LLVM type and one allocation-header struct.

`refHash` and `arrayRefHash` hash `vtexp`, the type pointed at, which is the
field `refIsSame` compares — so the table spreads. Hashing `vtype` instead would
put every `RefTag` in one bucket, since `vtype` is permanently `unknownType` on a
reference type node; linear probing would keep the lookup correct and turn it
into a scan.

## Memoization

| What | Keyed on | Where |
| --- | --- | --- |
| a declaration's analysis | the `TypeChecked` mark | `inodeTypeCheck` |
| a generic instance | the type arguments, compared with `itypeIsSame` | `genericMemoize` |
| a named type's LLVM type | the `llvmtype` field | `genlType` |
| a reference type's LLVM type | the interned `typeinfo` | `genlType` |
| whether a struct carries a borrow | the `carriesborrow` field, once the struct is type checked | `itypeCarriesBorrow` |
| whether a struct carries a borrow that is not `'static` | the `carriesending` field, once the struct is type checked | `itypeCarriesEndingBorrow` |
| whether a struct may hold a writable borrow a store can go through | the `carrieswritable` field, once the struct is type checked | `itypeWritableBorrowDepth` |
| whether a struct holds a traced reference | the `holdstraced` field, once the struct is type checked | `itypeHoldsTraced` |
| whether a struct holds an atomic value | the `holdsatomic` field, once the struct is type checked | `itypeHoldsAtomic` |
| whether a struct is bound to its thread | the `threadbound` field, once the struct is type checked and the answer did not lean on one still being laid out | `itypeThreadBound` |

**The `TypeChecked` mark is not primarily an optimization** — type check lowers
and replaces nodes, so a second walk corrupts the declaration. It is a
correctness requirement that happens also to make the work linear.

**Generic memoization is registered before the instance is checked**, which is
what lets a generic that recurses at the same type arguments terminate: the
inner call hits the half-built instance rather than cloning again.

## Measuring it

`shared/timer.h` defines the phases the compiler times itself on: `LoadTimer`,
`LexTimer`, `ParseTimer`, `SemTimer`, `GenTimer`, `VerifyTimer`, `OptTimer`,
`CodeGenTimer`, and `FlowTimer`. `-V 1` prints them. That split is the first
place to look — it separates the front end from LLVM's own optimization and
code generation, which usually dominate.

**`FlowTimer` is carved out of `SemTimer`.** Flow runs per function, inside type
check (and a type check can be nested in another function's), so
`fnDclTypeCheck` starts the flow timer round `blockFlow` and the path walk, and
then hands the time back to whichever timer was running. `-V 1`'s "Analysis" is
therefore semantic analysis *without* flow, and Analysis + Flow is what an older
compiler reported as Analysis. Being two clock reads per function, it runs only
when `-V 1` or more asks (`timerFine`). `-V 2` adds the count of functions flow's
gate marked ([Flow](../phases/flow.md), "The gate"), and the path walk's: the
functions it walked (and how many for borrow freezing), their loops, how many
loop bodies it walked again, and the most walks any one loop took
("The loan walk"); and the drop-flag client's: the functions it walked for
drops, and the variables it gave a flag ("Drop flags").

**`tools/flowbench/flowbench.py`** measures flow's cost before and after a
change: `python tools/flowbench/flowbench.py --base <master's conec>`. It
compiles the packages' sources, every suite file on its own, and the stress
files `tools/flowbench/genstress.py` writes (each a group of statements holding a
`&mut` across a loop that branches on it, repeated), taking each file's minimum
of 5 runs per timer with the two compilers' runs interleaved. It prints both
compilers' flow, front end (Analysis + Flow) and total, and the borrow-freezing
budget measured against the base. One compiler against a copy of itself reads
within 1% on the suite (flow −0.8%, front end −0.2%, total −0.2%, at 10 runs);
a single-file input moves a few percent from run to run, and `--runs 10`
steadies it. A single unrepeated compile varies by ±10%.

The baseline, on master `b5e182e1` with the flow timer added, 26 September 2026
(min of 5 per file, summed; ms). The gate column is from `-V 2` with the gate in
place, and is how many functions borrow freezing's own walk would visit:

| Input | Files | Lines | Flow | Front end | Total | Flow share | Gated functions |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| packages | 14 | 3,348 | 0.63 | 4.35 | 227 | 0.3% | 29 of 687 |
| suite | 732 | 36,181 | 22.0 | 144 | 2,149 | 1.0% | 242 of 7,482 |
| `many_500` (every function holds a `&mut` across a loop) | 1 | 22,505 | 2.59 | 14.0 | 130 | 2.0% | 500 of 512 |
| `plain_500` (the same, no borrow) | 1 | 18,505 | 2.27 | 12.4 | 122 | 1.9% | 0 of 512 |
| `big_250` (one function) | 1 | 2,509 | 0.31 | 1.71 | 68 | 0.5% | 1 of 13 |
| `big_1000` (one function) | 1 | 10,009 | 1.26 | 6.70 | 995 | 0.1% | 1 of 13 |
| `nest_3` (loops nested 3 deep) | 1 | 44,505 | 5.01 | 26.6 | 291 | 1.7% | 500 of 512 |
| `flat_3` (the same loops in sequence) | 1 | 44,505 | 5.00 | 26.4 | 310 | 1.6% | 500 of 512 |

Flow is linear (`big_1000` over `big_250`: 4× the code, 4× the flow time), and
LLVM is almost all of every compile.

**The loan walk's cost** ([Flow](../phases/flow.md), "The loan walk"), on master
`427ef895` against the change that added it, 26 September 2026 (min of 10 runs
per file for the packages and the stress files, 5 for the suite): flow +6.4% on
the suite (264 of 7,868 functions walked), +11% on the packages (29 of 687),
−1% on `plain_500`, 1.5× on `many_500`, where every function is walked;
`big_1000` over `big_250` 4.05, `nest_3` over `flat_3` 1.02 (no loop needed a
second walk). Total compile moved under 1% everywhere, and under 3% on
`big_1000`. About half the packages' figure is a fixed cost of the first walk in
a process — its code and buffers touched for the first time, some 5 µs, measured
on a file of one small function — and the rest is the second traversal of each
function walked.

**The check of a change through another name** ([Flow](../phases/flow.md), "A
change through another name"), on master `62e538e2` against the change that added
it, 9 October 2026 (min of 5 runs per file): flow +17.4% on the packages (56.7 to
66.5 ms over 62 compiles; the functions walked for loans went from 4,022 to about
4,640), +6.9% on the suite, +3.0% to +7.3% on the stress
files; total compile +0.5% on the packages, +0.1% on the suite, up to +3% on the
stress files. The flow budget is over on the packages and within on the suite. Where it goes: the
functions now walked (`FlowGateShape`: a function that lends a borrow of a value that may
change shape through a reference and also makes a call with a writable
argument: about 15% more walks on the packages and 2% on the suite), and the
verdicts on the calls made beside such a borrow. What kept it from being twice that:
what a type reaches is kept per struct (`RcMemo`), a gate that asks about a call's arguments only once a
borrow was lent before it, the check of a call made against globals asked only if a global holds the type
(`reshapeGlobalsReach`, and for a library's recorded globals `reshapeGlobalsReachFor`, whose one walk of what a
function runs is memoised by function: `siRunsRecordKey`), and a body's answer memoised by function, mode and type.

For anything finer, instrument and compile the corpus:
[Measuring](../diagnostics/measuring.md).

## What is not optimized, and deliberately

- **No incremental compilation.** Every compile is from scratch; the memo tables
  live and die with the process.
- **No parallelism.** The demand-driven walk is inherently sequential, and the
  global name-table hook stack could not survive concurrent walks.
- **`ir.h` aggregates every node header**, so touching one rebuilds everything.
  Accepted in exchange for not maintaining an include graph.
- **The compiler keeps no pass list of its own** — it is not trying to
  out-optimize LLVM, only to hand it IR it can optimize. A release build runs
  LLVM's standard `default<O3>` pipeline (`phases/generation.md`, section 2),
  which is most of a large package's release compile: `sculpt`, 12,900 lines,
  compiled in 5.1 s, 2.8 s of it optimizing and 2.3 s generating code (3 Oct
  2026, at O2; 2.7 s in all under the short list it replaced). A `--debug` build runs
  two passes, `globaldce` and `simplifycfg`.

## Hazards

- **The arena's silence is the hazard.** An uninitialized field does not crash;
  it reads as a plausible value.
- **Interning means shared mutable structure.** Two spellings of a
  runtime-identical reference type share one `RefTypeInfo`. Writing through one
  writes through both — which is intended, and is why that struct holds only
  LLVM handles.
- **A memo hit returns a node still under construction** in the generic case.
  That is load-bearing for recursion, and it means an instance may be observed
  before it is fully checked.
- **`--verify` and `--checktree` both cost time** and are off by default.
  Neither is a reason to skip them when changing generation.

## What lives elsewhere

- What a Cone construct costs at runtime: [Performance](../../../../doc/design/performance.md)
- How the source is organized: [Architecture](architecture.md)
- The constructor discipline the arena demands: [IR Nodes](../nodes/_index.md)
- Demand-driven scheduling and the marks: [Type Check](../phases/type-check.md)
