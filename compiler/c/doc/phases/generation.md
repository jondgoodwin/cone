Generation lowers the analyzed IR to an LLVM module and emits an object file. It
validates almost nothing — what it refuses in a program is only what nothing
before it can see: a C name declared two ways, which only the object file's one
symbol table can see (section 2, "Symbols, linkage and COMDATs"); an `as` onto
a struct of another size, which only the data layout measures
([cast](../nodes/cast.md)); and an untyped integer literal too large for the
`i32` default that nothing replaced, which only generation reaches after
everything that could have typed it has run ([literals](../nodes/literals.md),
`ErrorLitRange`); and on a GPU target, a global holding a reference and a
function calling itself, which only the module's globals and its calls show
(section 7). Every assumption in section 5 is a hard prerequisite,
and what guards them is uneven — the sites that meant *unreachable* report and
exit, while the ordinary value asserts beside them are compiled out of the
release build. Section 5 says which is which.

Read section 4 before writing any cast, GEP, load or store. Being one level of
indirection off is the characteristic bug in this phase, and it does not
produce a type error — it produces a value where an address was wanted.

*Provenance: read from source; the type lowerings, the allocation header and all
three enum shapes were measured against emitted LLVM IR. Claims about
unreachable paths are reading only, and say so. See [Measuring](../diagnostics/measuring.md).*

## 1. Principles — [derived]

⚠ **Read from source and measured against emitted IR.** **What has not been
checked with the author is the claim that these are ruling positions rather than
a description of the present arrangement.**

1. **Types are lowered lazily and memoized**, on `llvmtype` for a named type and
   on the interned `typeinfo` for a reference type. There is no type pass. ▸
   **Forbids** a whole-program type-lowering stage, and **settles** that adding a
   type costs a lowering function and nothing global.
2. **Symbols for the whole program are declared before any body is emitted**, so
   forward references resolve. **That is the only global ordering.** ▸ **Settles**
   that nothing else here may depend on visit order, which is what lets bodies be
   emitted in any sequence.
3. **Permissions and regions are erased.** They shape the allocation header and
   nothing else; move-ness, thread-binding and lifetimes are erased entirely. ▸
   **This is [Performance](../../../../doc/design/performance.md)'s central bet cashed in
   here**, and it **forbids** any safety distinction needing a runtime
   representation.
4. **Generation decides nothing about memory.** Every release, count adjustment
   and drop call was injected by flow analysis; generation replays the lists. ▸
   **Forbids** this phase reasoning about ownership at all — a double-release bug
   is a flow bug, and searching for it here wastes the search. What it adds of
   its own is the roots of traced references (section 3, "Roots"), which are a
   fact of where a value sits on the stack, not of who owns it.
5. **Every definition is separately discardable.** Each leads a COMDAT of its
   own, so the linker decides at symbol granularity rather than object-file
   granularity. ▸ **Settles** the one-object-file-per-package model: coarse
   objects cost nothing when inclusion is decided per symbol.

## 2. Ordering, and why setup runs before parsing

`main` calls **`genSetup` before `parsePgm`**, because `genSetup` computes
`opt->ptrsize` from the target data layout, and `stdlibInit` sizes `usize` and
`isize` from it. The front end's own type table depends on the target: literal
type inference, `castBitsize` comparisons, array-length types and the slice
length word are all sized before a token is read. An unusable `--triple` fails
here, before parsing.

**`genlProgram` gives the module the target's triple and data layout as it
creates it**, before any IR is built. The IR builder and the optimization passes
fold sizes, offsets and alignments against the module's own layout, and a module
with none gets LLVM's default, in which `i64` aligns to 4: pointer arithmetic on
a global would then fold to a stride the backend does not use.

`genlProgram` is a strict two-pass walk over the modules:

1. **Symbols** — `genlGlobalSyms` for every module, generating or not, skipping
   private nodes of non-generating modules. Declares every global and function.
   A skipped private node is declared on first use when a public inline body,
   generated in its caller, names it: `genlFnSym` and `genlVarSym` in
   `genlexpr.c` ask for the symbol rather than assume it.
2. **Implementations** — `genlGlobalImpl`, for modules flagged `FlagGenMod`;
   for every other module, `genlImportedInstances`, which generates only the
   instances this compile made of that module's generics. An imported package
   has no instance for an importer to link against — it cannot know which ones
   its importers make — so the importer defines each one it uses, from the body
   the include file carries. A private generic's instance counts too (a public
   generic's body may make one), and the symbol pass skipped it, so it is named
   here.

Then, **the program's entry** (`genlEntry`) and **its stitched init and final**
(`genlStitch`), which the entry or a call to `initAll()` or `finalAll()` asked
for (`genlStitchFn`, from the entry and from the intrinsic's case in
`genlFnCallInternal`): `cone.initAll` calls each module's `initfn` in
`pgm->initorder` (a C-named module's is left to `cone.ctor`, a static constructor
in `llvm.global_ctors` that `genlCtors` builds beside the entry, for the C-named
modules this object generates; [Module](../nodes/module.md), "Init and final"),
and `cone.finalAll` each module's `finalfn` in the reverse,
declaring the symbol of one this object does not define. They are built last
because they call what the passes above named. Both are internal, and share a
three-state flag, `cone.live` (0 never, 1 live, 2 finished), changed atomically as
each one's first act: the init runs only on a program never live and the final
only on one that is live, so two calls in a row (the entry's and a program's own)
run the modules once. Init runs once per process: an init on a finished program
panics (`PanicInitAgain`, conestd's `cone_panicInitAgain`). A final with no init in the
object runs always.
Where the program has a module named `actors` that declares a `programReturned`, `cone.finalAll` calls it first of
all, after the compare-exchange and before the first module's final (`genlStitch`, its own lookup in
`pgm->initorder`, not `actorRuntimeNames`: those seams are bound only where a module declares an actor or awaits). It is
a seam only the compiler calls: the runtime counts an await that dies unanswered from its first quiet after it
(`Stats.awaitsPending`, so aio's program-end line counts what actorhttp's final abandons).
**The entry** is the C `main`, `define i32 @main(i32 %argc, ptr %argv)`: it calls
`cone.initAll`, the program's own `main`, then `cone.finalAll`, and returns the
`main`'s result (an integer cast to i32; anything else is 0). The program's own
`main` — the bare, Cone-named `main` of an executable's root (`genlIsEntryMain`:
not a library, WebAssembly or GPU compile; not a function with a C name; with no
parameters or two) — is therefore declared under the internal symbol
`cone.main` (`genlGloFnName`), and is called with `argc` and `argv` if it takes
them. `genlIsVoidMain` treats `cone.main` as it does `main`: a `main` returning
nothing is generated returning `i32 0`. A `main` returning a Result is called
through the private function type check gave its module, `-mainresult`
(`propagateMainEntry`, `ir/exp/propagate.h`), which calls it, prints a failure's
error: for a type satisfying core's `Error`, core's `Error.reportFailure(&<Error)` (an `inline` static, so only a program that returns an error carries it) (`Error: `, `report(out)` and a newline into one record handed to conestd's `cone_mainErrorRecord`); for a type with only a `message()`, that through conestd's `cone_mainError`. It answers 1, or 0; the entry calls
that in its place and returns what it answers. A panic ends the process through
`abort`, and a call to C's `exit` leaves it, so neither reaches the final.
[module](../nodes/module.md), "Init and final".

**A `let` global is an LLVM constant only where this object gives it its value
and nothing writes it** (`genlGloVarIsConstant`): it has an initial value, is
not `extern`, not thread-local, and its type has no drop function. A global
without a value is assigned by its module's `init` at run time, an `extern`
one's value is another object's and may be assigned by that package's `init`,
and one whose type has a drop function is left in writable storage.
A constant's loads may be assumed never to change, and its storage may be
read-only.

**A `@threadlocal` global is LLVM `thread_local`** (`DclThreadLocal`, set in
`genlGloVarName` on the definition and on every declaration alike, since each
object reaches it through its own thread-local access sequence). The model is
general-dynamic, LLVM's default: right whether the global ends up in a program
or a shared library, relaxed by an ELF linker building an executable, and
ignored on Windows, whose one access sequence goes through the TEB and
`_tls_index`. Uses reach the global directly rather than through
`llvm.threadlocal.address`, which LLVM reads as the current thread's copy. It
is never a constant: the parser refuses a `let` one, and `genlGloVarIsConstant`
excludes it besides.

Both recurse into a type's method list, into a generic's
`genericinfo->memonodes`, and into an enum extension's copies of its base's
variants, the front of its `derived` list (`structEnumCopyCount`): neither
instances nor copies are any module's nodes. The copies are reached first, ahead of
a generic's own instances, because a generic extension's copies are templates and
their instances are reached only through them. An uninstantiated generic generates
nothing.

### Symbols, linkage and COMDATs

**The rules are not here.** What a symbol is spelled, what linkage it gets and
why are [Names and Namespaces](../../../../doc/design/names-and-namespaces.md), "Symbols"; this phase
lowers them, in two functions and a derivation:

- **`nameSymbol`** (`ir/name.c`, IR layer, no LLVM in it) spells the symbol of
  a function or global from the node alone: its owner chain, its declared name,
  and for an instance of a generic its type arguments, each spelled by
  `nameType`. `nameVtable`,
  `nameVtableImpl` and `nameVtableList` spell a vtable type, a vtable and a
  trait's vtable list. Nothing in generation builds a name string;
  `genlGloFnName` and `genlGloVarName` hand `LLVMAddFunction` and
  `LLVMAddGlobal` what `nameSymbol` returns.
- **`genlLinkage`** sets linkage, storage class and calling convention
  together, from the declaration facts and one argument, an `enum
  GenlDefinition`, saying what this object does with the symbol. For a
  declared node `genlDefinition` answers it: `GenlDeclared` unless
  `genlIsDefinedHere` — its module is flagged `FlagGenMod` or it belongs to a
  generic's instance (`dclIsInstance`), it is not `extern`, and a function has
  a body. A defined instance is then `GenlShared` in a described build and
  `GenlDefined` otherwise; anything else defined is `GenlExported` where a
  library compile exports it (`dclIsExported`, below), else `GenlDefined`. A
  vtable, which no node declares, is `GenlShared` in a described build and
  `GenlDefined` otherwise (`genlVtableDefinition`). It is the one place that
  decides them, and it sets no visibility. A `DclSystemCC` function takes the
  x86 stdcall convention on a 32-bit x86 target (elsewhere the C convention, since
  AArch64 rejects stdcall; `genlSystemIsStdcall`) whether defined here or not, and the DLL import
  storage class only when it is `extern`; every call to one is made with the
  convention too (`genlFnCallInternal`).
- **`genlComdat`** then derives the COMDAT selection kind from the linkage
  already on the global, at each definition site.

**One symbol is one LLVM global.** LLVM keeps one global per name and renames a
second one added under a name it holds (`abs.1`), which nothing defines, so the
link fails. Two declarations spell one symbol legitimately when both are
C-named — two modules that each declare C's `abs`. So `genlGloFnName` and
`genlGloVarName`, once the global is added and its linkage set, hand it to
**`genlClaimSymbol`**, which does nothing unless LLVM renamed it. Then the
global already holding the name is found (`LLVMGetNamedFunction`, then
`LLVMGetNamedGlobal`), and its declaring node in `gen->symnodes`, the list of
every declaration given a global so far, and one of them gives way:

| The two | What happens |
| --- | --- |
| neither C-named | `errorUnreachable`: two of Cone's own spellings meeting is a compiler defect. Nothing in the suite or Congo's tests reaches it: a candidate reached twice, an instance named by the symbol pass and again by `genlImportedInstances`, a method a vtable declared while its signature was typed, a module's `init` the stitch names — each finds its `llvmvar` set and returns before adding anything |
| the newcomer is local (internal or private) | it keeps the name LLVM gave it: nothing links against a local symbol's name. A private C-named definition beside an `extern` declaration of the same C name stays its module's own, and the declaration still reaches the C function |
| the holder is local | it gives the name up, taking a suffix (and a COMDAT renamed to match), and the newcomer takes it |
| both external, and they disagree — a function's LLVM function type (`genlFnDclType`, so a C-named one's C ABI shape) or `DclSystemCC`, a global's LLVM value type, permission or `DclThreadLocal`, or a function and a global | `ErrorCNameConflict`, at the newcomer, naming the holder's file and line |
| both external, both defined here | `ErrorCNameDefTwice` |
| the newcomer only declares it | it shares the holder's global, and its own is deleted |
| the newcomer defines it, the holder only declares it | the definition takes over: every use of the declaration and every node pointing at it is moved to the definition's global, the declaration is deleted, and the definition takes the name. So the linkage, calling convention, storage class and debug subprogram are the definition's whichever is generated first, and `genlFn` or `genlGloVar` attaches the body or the value to that one global |
| the holder is an external symbol the compiler declared itself | an LLVM intrinsic or a conestd entry it calls by name (`llvm.trap` and the `cone_panic…` entries, `genlPanic`): a function declaration shares it, cast to its own type where they differ. Anything else is `ErrorCNameConflict`. The compiler declares no C function of the C library: a region's memory goes back through the region's `free`, which calls `libc`'s. It declares seven of conestd's, and only while generating bodies, after every declaration has its global: `cone_gcframes` and `cone_traceRoots` (roots, below), `cone_panicIndex`, `cone_panicSlice` and `cone_panicAlloc` (a failed check, section 6), and the thread-locals `cone_barrierHook` and `cone_barrierCtx` (a barrier on the CPU, section 7), each looked up by name first and shared with any declaration already holding it |

"Defined here" is `genlDefinition`'s answer, not whether a body is written: an
imported module's `fn @c` body is a declaration in this object. An error leaves
the renamed global in place, so generation carries on and stays well typed, and
`genpgm` then emits nothing.

A section is all-or-nothing, so without further help every function an object
file defines ships whether or not the program can reach it. **Each definition
leads a COMDAT of its own, named for its symbol**, which lets the linker discard
the unreachable ones and, transitively, whatever only they referenced.

**Linkage and selection kind are not independent**, which is why the second is
read off the first rather than chosen beside it. A new kind of symbol has only
to reach `genlLinkage` and cannot end up with a selection kind that contradicts
its linkage:

| What the symbol is | Linkage `genlLinkage` sets | What `genlComdat` then does |
| --- | --- | --- |
| a definition of a program compiled with no build description — a function, a global, an instance of a generic, a vtable, a vtable list | `internal`: nothing outside the object may resolve against a program's symbols | `nodeduplicate` — nothing can collide with it, and a duplicate within the object is a real error |
| in a described build, library or program, an instance of a generic, a member of one, or a vtable (`GenlShared`) | `linkonce_odr`: every object that uses it defines it, all the copies are the same, and an unused one may be dropped | `any` — the linker keeps one copy. `nodeduplicate` would make the copies a duplicate-symbol error (LNK2005), and internal would leave two vtables with two addresses |
| a *function* of such an instance, in a release program (below; `--private-instances` caps its size) | `internal`, set once the body is generated | `nodeduplicate`; the object's own copy |
| a library's export (`GenlExported`) | external: an importer's object links against it, and the optimiser keeps it though the library itself may never use it | `nodeduplicate` — one package defines it |
| a described build's other definitions — a program's, or a library's that are not exported, and every vtable list | `internal` | `nodeduplicate` |
| `main`, or a public C-named definition (`pub` and `@c` export to C) | external | `nodeduplicate` — a duplicate definition is a real error and stays one |
| a private C-named definition | `internal`, as a program's | `nodeduplicate` |
| a definition nothing outside can name — an anonymous `fn`, a string literal | `internal`, set at the site that names it | `nodeduplicate`; nothing can collide with it in any case |
| a declaration — an imported module's function, an `extern` | external, since an LLVM `declare` can be nothing else | nothing: **only a definition may lead a COMDAT**, and `LLVMVerifyModule` rejects one that does not |

**A library compile** is one whose build description says `output: library`
(or `--library` with no description), which sets `opt->library`;
`genlProgram` then records the root module in `gen->libroot`. What it exports
is `dclIsExported`'s answer, the rule L1 and L5 of [Names and
Namespaces](../../../../doc/design/names-and-namespaces.md), "Linkage", state.
It lives in the front end (`ir/export.c`), not here, because the include-file
generator asks the same question to decide what the include file declares
([module](../nodes/module.md), "Generating the include file"), and one function
answering both is what keeps the object and the include file from disagreeing:

- only a definition of the package's own modules — the root, or a module whose
  chain of owners reaches it — never `core` or a package the search path
  compiled in beside them;
- never an instance of a generic, nor a method or static of a generic type's
  instance, nor a function or global of a generic module's instance
  (`dclIsInstance`, which asks the owners too, up to the module: a member of a
  type's instance carries no instantiating node of its own, only its type does,
  and an instance module answers for everything it holds) —
  those are shared instead, below;
- a declaration name resolution marked `DclExpandReached` — named by an
  `inline`, generic or macro body, a trait's default or a generic type's method,
  bare or through a path ([Name Resolution](name-resolution.md), "Contract");
- a module's `init` and its `final` (`DclLifecycle`),
  public or not: the program's stitched init and final call them from its own
  object;
- a public function or global of a module;
- a function of a type an importer can reach — a public type, one an
  expanded body names, or one the package's include file declares
  (`DclIncluded`, which the include-file generator writes before any code is
  generated: an importer holds values of such a type through a field or a
  signature, whether or not it can name it) — where the function is public, or the type holds an
  expanded body (`typeHoldsExpanded`) or its module holds one anywhere
  (`modHoldsExpanded`), which can reach a private method through a receiver
  that name resolution never binds, a type's private members being its
  module's, or the function is the
  type's `final` or `clone` (`fnIsTypeLifecycle`), which an importer's object
  calls wherever it drops or copies a value of the type, naming neither
  (`module_init_link` drops a package's type whose `final` is private), or,
  in a region ref, one of the methods the compiler calls at a reference's
  events — `alloc`, `init`, `aliasRef`, `dealiasRef`, `free`, `mark` — which an
  importer's object calls wherever it allocates, copies, drops or traces a
  reference into the region (`fnIsTypeLifecycle` too; `region_traced_link`
  allocates from and traces into a package's region whose methods are all
  private and none inline), or the
  function satisfies a requirement of a trait the type is (`fnIsTraitMethod`),
  which a vtable an importer builds calls. That is asked of every trait the
  type took members from (its `traits`), so a later name of its `is` list
  counts as its first does, and so does a trait one of them is
  (`module_build_trait_methods`).

Everything else is internal, as in a program.

**A described build shares** what every object using it produces, the row L2
describes: `opt->described`, set by `parseBuildDesc` for a library or a program
alike, makes an instance of a generic, every generated member of a generic type's
instance, and a vtable `GenlShared`, which `genlLinkage` lowers to
`linkonce_odr` and `genlComdat` reads as a COMDAT of `any`. The generic's own
package defines the instances it uses; each importer defines the ones it uses,
from the full body its include file carries (a generic cannot be `extern`);
identical instances in two objects merge at link, and one only an importer
makes is in that importer's object alone. **A release program keeps its
instance functions to itself** (`genlInstanceIsPrivate`). Shared, an instance
is a `linkonce_odr` function LLVM has to keep a body of for the linker, and one
it chooses not to inline is called out of line, its argument's address taken
and the value spilled (measured 31 Oct 2026: core's `Option[Rc[..]]` drop glue,
called out of line on every decrement, made richards 2.6 times slower than the
same IR with the instances internal). A large one loses as well: LLVM
cannot specialise a `linkonce_odr` function on the one function pointer every
caller passes, so `pdqSort[u32]` called its comparator for every comparison
(`sortUnstableBy` on 1M `u32`, 41 ms; 21 ms with the instance internal, as with a
closure). So a function of a shared instance, generated in a program
compile (not `--library`) that is release and described, is set `internal`
whatever its size, unless `opt->privateinst` caps it: the instance is then
refused when its body is more than `opt->privateinst` LLVM instructions as first
generated, before any optimisation (`--private-instances=n`,
`DefaultPrivateInstances`, which is no cap; 0 shares all). The size is measured on the generated function because a reshaped
private copy cannot safely be merged back afterwards, so the decision precedes
optimisation. A capped-out instance stays `linkonce_odr`, one copy per program; a
library keeps all of its instances shared, since its importers may link against
them; a debug build keeps one copy (it compiles faster and a breakpoint lands in
one place). A generic's global (its statics) and a vtable are never decided by
size: they stay `linkonce_odr`, one object per program, because a counter must
count once and a vtable's address tells a type apart. A function's address is
therefore not promised to agree across objects (a private copy per object, and
the linker's identical-code folding `/OPT:ICF` may then merge or not): the
language promises it only within one object (`generic_fn_address`). So a
program's copy of a generic instance and a library's copy may have different
addresses; equality is promised only within one object. A vtable is shared because pattern
matching tells a concrete type by comparing a virtual reference's vtable
address with the one its own object built (`genlIsType`): a reference built in
the program and tested in the library matched nothing while each object kept
an internal copy (measured 23 Sep 2026). The vtable list stays internal — it
holds the implementers one compile saw, so no two objects could agree on one;
so does a folded method's thunk, which a surviving vtable reaches in its own
object. **A compile with no build description is unchanged**: it is the
program's only object, and its instances and vtables are internal.

That last row is why the attachment is at the definition sites and not in the
symbol pass. An imported module's functions have bodies in the IR and are
declarations in this object; `genlIsDefinedHere` tells them apart for the
linkage by asking the owning module for its `FlagGenMod`, and the COMDAT is
attached where the body is generated.

**The rule reaches only what passes through `genlComdat`.** A global built with
`LLVMAddGlobal` and never handed to it sits in a shared section, is not
individually discardable, and keeps alive everything it names. A vtable did
exactly that: a struct coerced to `&<Trait` kept every one of its trait methods
in the image whether or not anything ever dispatched. The call sites are
`genlFn`, `genlGloVar`, `genlVtableImpl`, `genlVtableImpls`, `genlStitch`, and the
`StringLitTag` case in `genlAddr`. **A new kind of generated global needs a
seventh.**

**Not every object format has COMDATs, so `genSetup` asks the triple** and stores
the answer in `gen->comdats`. Mach-O has no COMDAT concept and needs none — its
assembler emits `.subsections_via_symbols`, which already lets the linker strip a
symbol at a time — while WebAssembly lowers only `any`, so on wasm every symbol
is mergeable whether it wants to be or not. Both are hard errors inside LLVM's
backend rather than something it works around, and the C API exposes no
object-format query.

**An anonymous `fn` literal is given a name and internal linkage** in `genlFn`,
because it is lifted to module scope with neither. It needs a name for a COMDAT
to be named after, and internal linkage because the name LLVM's mangler invents
for an unnamed symbol — `__unnamed_1` — is the one every other object file
invents too; it is set here rather than left to `genlLinkage` so that it holds
in a package compile as well. Internal linkage lets the inliner delete the ones
nothing calls and fold the rest into their callers, so an unused literal never
reaches the object file — as for every other internal definition. The suffix LLVM
appends to keep `anon` unique is the module symbol table's counter, so it shifts
when unrelated globals are added.

**A `main` returning nothing is generated returning `i32 0`** (`genlIsVoidMain`).
The C runtime takes what `main` returns as the process's exit status, and Cone's
`void` lowers to the empty struct `%void`, whose `ret %void undef` left the
status to whatever the return register held. So `genlGloFnName` declares such a
`main` with an `i32` return, `genlFn` sets `gen->exitzero` for its body, and
`genlReturn` returns 0 at every return; `genlFnSym` hands a call or a reference
to it the function bitcast to the type its signature declares, so the IR stays
well typed. The test is the symbol `main` or `cone.main` (the program's own
`main` behind the entry, below), as `genlLinkage`'s is for `main`, so a C-named
entry, `fn @c("main") start()`, is treated alike. A `main` that declares a
return type returns what it returns, and the entry the compiler builds hands it
on as the exit status.

`genlFn` per function: entry block, a dummy `allocaPoint` alloca, an alloca and
store for **every** parameter, then `genlBlock` on the body, then, where the
function holds a traced reference, its frame's push and pops (`genlRootFrame`,
section 3, "Roots"), then erase the alloca point. Every parameter and local is memory-backed on purpose — the
comment is that all allocas belong in the entry block so `PromoteMemoryToRegister`
and SRoA can undo it.

`genpgm` then settles the blocks no path reaches and checks every block's
terminator (section 6, "A jump ends the path"), optionally verifies, dumps `.preir`, runs LLVM's new pass manager
through `LLVMRunPasses`, dumps `.ir`, and emits. **A release build runs LLVM's
standard pipeline, `default<O3>`**, handed the target machine, so that the
inliner's, the vectorizers' and the unroller's costs are the target's: the
`--cpu` and `--features` the machine was made with, `generic` by default (on
x86-64, SSE2 and no more). That is the pipeline clang's `-O3` runs: SROA,
instcombine, inlining, LICM, unrolling, dead global elimination (so an
internal definition nothing reaches is gone from `.ir`), and the loop and SLP
vectorizers. Measured against `default<O2>` (5 Nov 2026, LLVM 23), O3 ran
`nbody` 13 to 14% faster wherever its code was placed and matrix products an
uncertain 2 to 8% faster, for about 6% more compile time and exe size; a few
rows ran 2 to 4% slower. A loop's position alone can move a row by more than
that (`fannkuch` by 13% at either level), so a comparison of the two levels
needs its loops at matched positions. **No float is ever reordered**: generation marks no
operation fast-math or contractable, so a vectorizer widens only what keeps
each lane's operations in their written order (a loop scaling a slice, a
matrix's columns), never a sum over a loop, and no multiply and add are fused,
whatever the CPU. A `--debug` build runs only
`globaldce,function(simplifycfg)`, with no target
machine, and turns off the code generator's optimization and enables DWARF. It
runs no pass that promotes a stack slot to a register (`mem2reg`, `sroa`, `gvn`),
so every variable stays in its slot for a debugger to read (section 3,
"Variables"). A GPU target's pipeline is its own, at every level (section 7). **There is no
`--release` flag** — release is the default and `--debug` turns it off.

**`--sanitize` adds one pass to the end of the CPU pipeline**, whichever it is:
`asan` under `address`, `tsan-module,function(tsan)` under `thread`, as text appended
to the pipeline handed to `LLVMRunPasses` (`genlSanitizePasses`). The pass adds the
checks to the loads and stores of every function carrying the sanitizer's attribute,
which generation puts on every function it defines; the attribute alone checks
nothing. At the end, as clang places it, so that an access the optimizer removes is
not checked and the optimizer does not see the checks. `leak` runs no pass: it only
looks for lost blocks at exit, and its link takes `-fsanitize=leak`, which lacks the
functions a check calls. A GPU target runs none.

A `--lto` pre-link follows the sanitizer's pass with
`canonicalize-aliases,name-anon-globals,assign-guid`, which LLVM's pre-link pipeline
runs at its end for the ThinLTO link: the address pass leaves globals unnamed, on which
that link crashes, and both passes make functions with no GUID, on which the module
summary's writer does.

**Only what live code reaches is emitted**, in a debug build as in a release
one. `.preir` is what generation wrote, every function included; the `globaldce`
that opens the debug pipeline (it is in `default<O3>` already) deletes each
definition with internal, private or `linkonce` linkage that nothing refers to,
and then whatever only it referred to, before anything else runs, so `.ir`
and the object have only what live code reaches. The roots are the symbols the
object makes visible, which `genlLinkage` decided — `main` and a public C-named
definition, a library's exports (`GenlExported`), and so a library's module
lifecycle functions its importers call by name — and everything they refer to:
a function whose address is taken, a closure, a vtable and the thunks in its
slots, a type record, a finalizer a live drop calls. No list of roots is kept
here, so nothing a live symbol refers to can be dropped. It exists for the
constants of the build: the untaken side of an `if` on one is not generated
(section 6), and a helper holding only that side's calls, called from nowhere
else, is dropped with it, with its calls to symbols the target does not have.
The dead bodies are generated first, so this saves the object and the linker
the work, not the compiler. A GPU target runs its own `globaldce`, after its
kernels are settled.

## 3. Type lowering

| Cone | LLVM |
| --- | --- |
| integer / float | `i1`…`i64`, `float`/`double`. bool is a 1-bit unsigned, char a 32-bit one |
| **`void`** | **`%void = type {}`** — a zero-field named struct, *not* LLVM `void`. A function returning nothing returns `%void`; so does `nil` |
| **permission** | **`%void`** — permissions are fully erased |
| `*T` | `ptr` |
| **`&T`, `&mut T`, `Rc[T]`, `Uni[T]`** | **`ptr`, identically.** Region and permission contribute nothing to the reference value |
| **`&str`, `Uni[str]`, `Rc[str]`** (any reference whose target carries its length, `refIsFat`) | **anonymous `{ ptr, usize }`**, as a slice's, in every region and for a borrow |
| **`&Array[T]`** | **anonymous `{ ptr, usize }`** — element pointer at 0, element **count** at 1 |
| **`&<Trait`** | **named `{ ptr, ptr }`** — the object, then its vtable |
| `fn` signature | `LLVMFunctionType`, never varargs; a `&fn` is a `ptr` to it. A signature marked `ccall` (a C-named function's, and the pointee of `&fn @c`) has its structs lowered to the C ABI's shape ("C-named functions and the C ABI", below) |
| struct / trait | named struct, fields in declaration order. **A trait's body is its own fields**, which are a prefix of every implementer's, so `&Trait` points at the trait's layout and reaches the fields the trait declares. Only a type declared `@opaque` is left an opaque LLVM struct, and `DeclaredOpaque` — not `OpaqueType` — is what says so: a trait carries `OpaqueType` because it has no size as a *value*, which does not mean it has no fields |
| enum | `i8`…`i64` by `EnumNode.bytes` |
| tuple | anonymous struct |
| array | nested `LLVMArrayType`; each dimension must be a `ULitTag` |
| **vector `Vector[T, N]`** | **`<N x T>`** (`LLVMVectorType`). A mask, `Vector[bool, N]`, is `<N x i1>`. Size and alignment are LLVM's: the whole is the alignment (16 for four floats), and a count that is not a power of two is padded up. A vector argument or result of a C-named function is handed to LLVM as it is, which the x86 back end passes as C does `__m128` (section 3, "Vectors"). A vector in memory is its lanes one after another, except a mask's, which is bits and is never read lane by lane |

Every pointer is LLVM's opaque `ptr`, whatever it points at: the table's pointee
lives in the Cone type, never in the LLVM one (section 4).

**A pointee is generated after the type that reached it, not inside it.**
Lowering a `*T`, `&T` or `&Array[T]` queues `T`, and `genlType` generates the queue
when the outermost type it was asked for is done, before returning to anything
but type generation. Generated in place, a struct reaching itself through a
reference is reached again while its own body is still empty: with `A` holding
`Uni[AState]` and `AState` holding `Option[A]`, sizing `Some[A]` there measured
`A` as nothing, and `Option[A]` came out one byte. Nothing outside type
generation sees the difference, since every pointee is generated before
`genlType` returns to it — which the nullable-pointer flag (below), set when an
enum is generated and read by expression generation, needs.

Verified: `&Array[i32]` emits `{ ptr, i64 }`, with `extractvalue ..., 1` yielding a
*count* of 3 for a 3-element array — not a byte length.

**Erased with no representation at all:** lifetimes (`LifetimeTag` has no
lowering case and would assert), `QuesTag`, `BorrowRegTag`, move semantics,
thread-binding.

### Vectors

A `Vector[T, N]` ([vector](../nodes/vector.md)) is LLVM's `<N x T>`, so an operator on two is the
instruction a number's is on the whole value, and `genlFnCallInternal` hands an intrinsic whose first argument
is an LLVM vector to `genlVectorIntrinsic` (`genlvector.c`) before it asks the other type kinds. What that
file adds to the scalar's lowering:

- **Division is checked as a whole.** An integer `/` or `%` compares the divisor with zero and, signed, the dividend with the
  type's minimum beside the divisor with -1; each is reduced to one flag with `llvm.vector.reduce.or`, the two
  are ORed, and one branch goes to `genlPanic` (`PanicDivide`, which `cone_panicDivide` in `packages/conestd/panic.cone`
  reports with the line) before the `udiv`/`sdiv`/`urem`/`srem`. On four `i32` lanes that is about eight
  instructions and one branch (`vector_genllvm`), against four `idiv`s that each cost more.
- **A scalar integer's `/` and `%` are checked the same way** (`genlScalarDivideCheck`, in `genlFnCallInternal`):
  zero, and signed the minimum by -1, go to `PanicDivide` before the `udiv`/`sdiv`/`urem`/`srem`; a constant divisor
  that is neither zero nor (signed) -1 is not checked. A float's is not.
- **A shift is defined past the width,** lane by lane, as a scalar's is (`genlVectorShift`).
- **Reductions are LLVM's vector reductions,** called by name with the vector's type (`llvm.vector.reduce.add`,
  `.fadd` started at -0.0, `.fmul` from 1.0, `.smin`/`.umin`/`.fmin`, `.or` and `.and` for `any`
  and `all`). A float sum carries no fast-math flag, so it is the ordered sum: generation marks no float
  operation reassociable.
- **A conversion is a type literal** (`TypeLitTag` whose type is a vector or an array,
  `genlVectorConvert`): an array to a vector and back through a slot of the vector's type (a store
  of one, a load of the other; the optimizer sees through it), a mask to and from an array of `bool` lane by
  lane, a vector to a vector lane by lane (`genlVectorLanes`), a mask's `select`, and a number into every lane.
- **A lane is an element of the vector in memory** (`genlVectorLane`), so `v[i]` is a load or store of a
  scalar through its address, bounds checked against the lane count; SROA turns it into an
  `extractelement` or `insertelement` where the vector lives in a register. A mask's lane is the exception:
  its bits have no address, so `m[i]` is an `extractelement` of the mask's value (`genlMaskLane`).
- **Lanes picked and vectors joined are one `shufflevector`** (`genlVectorShuffle`, a type literal of
  two arguments or of the vector and literal positions): a pick of a join is a shuffle of the join's
  two vectors, so `a.join(b).(0, 4, 1, 5)` is one instruction; a single position is an `extractelement`.
- **A slice's `load` and `store` check their span once** (`genlSliceSpan`: `at` below `count - N + 1`,
  else the index panic with the last lane's index) and are one `load <N x T>` or `store` of the whole
  vector at the lane's alignment.
- **`gather` and `scatter` check every index once before touching memory** (`genlGatherIndices`: a vector
  compare against the count, `reduce.or`, one branch to the index panic) and are one `llvm.masked.gather` or
  `llvm.masked.scatter` with all lanes on (`genlGatherScatter`); see `nodes/vector.md`.

### C-named functions and the C ABI

A struct handed to LLVM as a first-class value crosses a call one register per
field, which no C ABI does. (Cone's own convention passes one of more than 16
bytes, holding more than two scalars, by a pointer instead, to its caller's
own storage where nothing can change it during the call, and returns an
aggregate as a vector, as integers or through a slot: section 6, "Large
aggregates" and "Lending a place to a call", which leave a C-named
function's convention alone.) So a
**C-named function a module owns**
(`genlIsCAbiFn`: `DclCName`, its owner a module) — an `extern` one C defines,
a body C calls — has its structs lowered in `genlcabi.c`, the one place that
knows the platform's C ABI (`gen->cabi`, `genlCAbiTarget`, from the triple).
For **Win64**, as clang lowers the same C declaration for
`x86_64-pc-windows-msvc`: a struct of 1, 2, 4 or 8 bytes is one integer of its
size, whatever its fields; any other size is a `ptr` to a copy the caller makes
in its own frame; and a return of any other size is `void`, through a hidden
first parameter marked `sret(%T)`, the caller's result slot. For **SysV
x86-64**, as clang lowers it for `x86_64-unknown-linux-gnu`: a struct of up to
16 bytes has each eightbyte classed INTEGER (any integer or pointer in it) or
SSE (floats only) from its flattened scalars (`genlCAbiWalk`; a packed
misalignment or anything else is memory), and crosses as one scalar per
eightbyte (`genlCAbiEightbyte`: a lone scalar as itself, two floats as
`<2 x float>`, otherwise an integer of the bytes it uses, an `i24` for three
chars), so an eightbyte is one argument and two are two arguments, or a
returned `{ lo, hi }`. A larger struct, or one that finds fewer integer (six)
or SSE (eight) argument registers than it needs, is copied to the stack: a
`byval(%T) align 8` pointer, unless no integer register is left and it is
8 bytes or less, when it is the integer of its size. A larger return is
`sret(%T) align N` and takes the first integer register. For **arm64 Apple**
(AAPCS64 as Apple varies it), as clang lowers it for `arm64-apple-macos`: a
struct of one to four members of one floating-point or short-vector type,
nested or in arrays, with no padding (`genlCAbiHomog`, a homogeneous
aggregate), crosses as `[N x T]`, one SIMD register each, and returns as the
literal struct `{ T, ... }`; any other struct of up to 16 bytes crosses as an
`i64` or a `[2 x i64]` (an `i128` if it is 16-byte aligned), and returns as
those, but as the integer of its size when it is 8 bytes or less (an `i24` for
three chars); a larger one is a `ptr` to a copy the caller makes (never
`byval`), and returns through `sret(%T) align N` (`genlCAbiArm64Apple`). Where
the registers run out, and the packing of stack arguments by their natural size
that Apple adds, are left to LLVM's AArch64 back end, as clang leaves them, so
the plan counts no registers there. A char or a short is widened by its sign,
as on SysV, since Apple has the caller widen it. The buffer a struct is split
through (`genlCAbiBuf`) holds the whole struct, a homogeneous aggregate of four
doubles being 32 bytes. The plan for a whole
signature (`genlCAbiPlan`) is made where it is needed, from the types alone, in
`genlFnDclType`, the declaration's marks, a call, a prologue and a return,
which therefore agree. **wasm32 is not built**: its structs still cross whole,
which matches its C ABI only for a struct of one scalar.

**The convention is part of a function reference's type.** A function a module
gives a C name has `FnSigNode.ccall` set (`dclInfoJoin`, the same condition as
`genlIsCAbiFn`), and a written `&fn @c (...)` sets it on the signature after the
`&fn` (`parseFn`, `parseAmper`). `fnSigEqual` and `fnSigMatches` compare it, so
`&f` of a C-named function and `&fn @c (...)` are one type, `&f` of a Cone
function and `&fn(...)` another, and neither coerces to the other nor to a
callable (`&<fn`; `refvirtMatchesRef`); the mismatch is refused where it is
written under `ErrorFnRefConv` (`fnSigConvRefusal`, reached from the sites that
report a failed coercion, `iexpMismatchMsg`). There is no thunk. A signature
with `ccall` is typed as the C ABI passes it (`genlCAbiFnType`, from
`genltype.c`), and a call through a reference to it is made in that
convention (`genlFnPtrCall`), exactly as a direct call to the function is. A
type's method stays Cone's even when `@c` names it, so a reference to a method
is a plain `&fn`. A symbol spelled from such a signature carries a `C`
(`nameType`).

An **integer narrower than C's `int`** keeps its LLVM type, but carries the
widening C's convention gives it in its register (`genlCAbiExtend`), on the
declaration or definition and at each direct call (`genlCAbiMark`), as
an argument and as a result. A `bool` is C's `bool`, `zeroext` on Win64, SysV
and wasm32 alike; without it a bool whose register's upper bits were never
cleared reaches C, which trusts the whole byte, as that register's low byte. An 8- or
16-bit integer is `signext` or `zeroext` by its sign on SysV and wasm32, and
unmarked on Win64, where the callee widens it: the marks clang gives the same
C declaration for each target. A C-named body's incoming bool is then trusted
to be 0 or 1. A `bool` field is one byte holding 0 or 1, as a C `bool` field
is, so a struct holding one needs nothing more.

An **enum with no payload** is C's enum: it crosses as the integer its tag is,
with that integer's marks, although its LLVM type is a struct of one
(`genlCAbiEnumTag`, which `structEnumIsTagOnly` answers). On arm64 Apple this
decides where the arguments after it are: past the eighth integer argument, an
integer takes its own size on the stack, and a struct of one takes eight bytes.
On wasm32 it crosses whole and unmarked, as every struct does there. An enum
with a payload crosses as any struct does.

Only a Cone **struct** is lowered (`StructTag` whose LLVM type is a struct). A
slice, a virtual reference, a tuple or an array has no C counterpart and keeps
Cone's convention — a slice's pointer and length arrive as two arguments, which
is how a C function's `(char *, size_t)` takes them. A struct the
nullable-pointer optimization made a bare pointer is a pointer. `cstr`, C's
`const char *`, is a struct of one raw pointer, not made a pointer by anything:
it is 8 bytes, so Win64 passes and returns it as one integer, the register a
pointer is in, and C reads it as the `char *` it is. It has no case of its own
here.

The lowering is applied at the four places a function's values cross:
`genlFnDclType` (its LLVM function type, which `genlGloFnName` declares and
`genlSymAgree` compares), `genlFnDclCall` (a direct call, from
`genlFnCallInternal`: the integer made through a stack slot, the copy, the
result slot, and the Cone value rebuilt from what came back),
`genlFnDclParm` (each parameter's Cone value in `genlFn`'s prologue) and
`genlFnDclReturn` (`genlReturn`, through `gen->fndcl`). Every other function
passes through the same four with its Cone signature untouched.

**Not lowered:** a call through a `&fn`, which is typed by its Cone signature
(`genlPointeeType`) and carries no widening marks. A C-named function's address handed to C is right, since
C calls it; Cone calling a C-named function with a struct parameter or result
through a `&fn`, or C's function pointer with one, is not (such a call takes
Cone's convention, section 6, "Large aggregates"). A type's `fn @c` method keeps
Cone's convention, since a vtable slot calls it by its Cone signature.

### Enums

Three shapes, the first two chosen in `genlSetupTaggedTrait`:

- **Nullable pointer.** Exactly two variants under `SameSize`, one with one
  field and one with two whose second is a pointer-like: **no struct is emitted
  at all**, and the value *is* the pointer. A null pointer is the empty variant.
  A slice or a virtual reference is two words, and the value is that pair: its
  first word, the pointer, null is the empty variant, so the literal writes that
  word and the variant test (`genlIsType`) and the drop read it, the second word
  left alone. That is why no slice may be made with a null pointer word, empty
  or not: the only place a slice is made from a raw pointer, the `sliceFromParts`
  intrinsics (and `uniArrayFromParts`, which makes an owner's pair the same way), swaps a null pointer for the element's alignment as an address
  (Rust's `NonNull::dangling()`), and every other slice (a sub-slice, a
  reference to an array) derives from a non-null one. Each enum decides this for its own set: an extension's variants are copies, so an
  `Option`-shaped base keeps the layout whatever extends it, and the extension, with
  a third variant for which there is no pointer to be, is tagged. The same holds per
  instance: `Option[&i32]` is a bare pointer beside a tagged instance of an enum
  extending `Option[T]`.
- **Same size.** Each variant is re-emitted as a named struct with `[N x i8]`
  trailing padding to one size: the largest variant's store size, rounded up to
  the strictest alignment of any variant's field, or a byte-aligned largest
  variant would leave a stricter one padded past it. Reading a `%Shape` as a
  `%Circle` is safe only because they are the same size.
  - **The enum's own body is its own fields, then its payload** out to that
    size, then a zero-length array of the most strictly aligned field type where
    the members alone would under-align it. **It is never a copy of one
    variant's layout**, because an enum value is loaded, stored and passed as a
    first-class aggregate, and LLVM does not carry an aggregate's padding bytes:
    a smaller variant's field in a hole of the largest's layout — a `bool` at
    byte 1 beside an `i32` at byte 4 — was lost in the copy. The enum's own
    fields are the discriminant and any common fields, which begin every variant
    at the same offsets, so a common field or the tag is still read by index.
  - **The payload is a scalar wherever every variant that has anything in those
    bytes has the same integer, float or pointer there, and integers everywhere
    else** (`genlEnumPayload`), the members explicit through to the size so no
    padding is left that a variant uses. The integers (`genlEnumWords`) each sit
    at their natural alignment and are no wider than the enum's alignment, up to
    8 bytes: `Option[i64]` is `{ i8, i8, i16, i32, i64 }`, and an `i64` beside an
    `f64` is `{ i8, i8, i16, i32, i64 }` too, the last `i64` carrying either.
    An array, a vector or any other type, and every variant's leaves past 64
    between them, are covered by those integers. **Why:** an `[N x i8]` is loaded
    and stored one byte at a time, so a `match` or a move of an
    `Option[Result[IoBuf, AnyError]]` was mostly byte moves, and the word reloads
    after them waited on the byte stores (measured 7 December 2026). A byte
    array is also what scalar replacement cannot see through: a loop over
    `Option[i64]`s did not vectorize until the `i64` was named (measured
    8 October 2026). An enum aligned to 1 keeps bytes, having nothing wider to
    use. A variant's own padding out to the enum's size stays bytes: it holds
    nothing of that variant. The GPU keeps the bytes and integers below.
  - **On a GPU target the padding carries the alignment itself**: bytes out to
    the strictest alignment, then integers of that size (`Option[f32]` is
    `{ i8, [3 x i8], [1 x i32] }`), since a zero-length array is a runtime
    array to SPIR-V, which its OpenCL form refuses (`LLVM ERROR`). Integers
    have no holes either. An alignment past 8 keeps the zero-length array.
  - **Every variant is in exactly one enum's list**, so an extension's copies are
    padded to the extension's size and the base's own variants to the base's.
- **Unpadded**, for an `@unsized` enum: each variant keeps its own size, the
  discriminant still first. Measured, for an empty variant beside one holding
  three `i64`s: `%Ping = { i8, i32 }` and
  `%Payload = { i8, i32, i64, i64, i64 }`.

The discriminant is an ordinary field flagged `IsTagField` whose type is an
`EnumNode`, lowered to `i8`, `i16`, `i32` or `i64` by its `bytes`.

⚠ **Its width is not decided here.** It follows the largest tag **value**, not the
variant count, and a value the author pinned is invisible in `derived->used` — so
type check settles it, where the pinned values and any declared integer type are
both known. Generation reads `bytes` and does not adjust it.

### Vtables

A named `"<Trait>:Vtable"` struct whose fields are, per slot, either a function
pointer, called with the function type `genlVtableSlotFnType` gives it, **whose
self parameter is erased to a plain pointer** so one slot type serves every
implementer, or an `i32` **byte offset** for a virtual field, **then one last
`ptr`: the implementer's core `TypeRecord`** (`genlTypeRecordOf`, so its size,
alignment and finalizer), which an owning virtual reference's death reads
(`genlVirtRecord`; [references](../nodes/references.md), "Generation"). Last,
so every slot's `vtblidx` is what it would be without it and a dispatch pays
nothing for it; every vtable has it, a marker trait's too, so none is empty.
One `internal
constant` per implementing struct, plus one internal list per trait, prewired in
`derived` order for the enum-to-virtref coercion. `nameVtable`, `nameVtableImpl`
and `nameVtableList` spell the three from the trait and implementing type nodes.

**An implementer's vtable address is its type's identity through that trait**: a
downcast, `v is Circle` or `case let Circle(c)` on a `&<Shape` or a `Uni[Shape]`,
compares the virtual reference's vtable pointer with `Circle as Shape`'s
(`genlIsType`), so there is no identity field. That holds only while each
(trait, type) pair has one vtable in the image, which three things keep:
- **Every object that builds it shares it.** In a described build the vtable is
  `linkonce_odr` in a COMDAT of `any` ("Linkage" above), in a debug and a release
  build alike, and the linker keeps one copy; a build with no description is the
  program's only object, so its internal vtables have no second copy to disagree
  with.
- **A literal's global may be merged with an equal one.** A string literal's global and a constant
  array literal's are `unnamed_addr` (`genlAddr`, `StringLitTag` and `ArrayLitTag`), so a program may
  not rely on two equal literals having different addresses, or one having the same address in two
  places; a `const` is a value written out once per use, and a module `imm` table is the one copy.
- **Two vtables never fold into one.** Neither carries `unnamed_addr`, so LLVM
  merges no two. The linker's identical-COMDAT folding (`link.exe`'s default
  `/OPT:ICF`, which Congo's release link gives explicitly as `/OPT:REF,ICF` because
  `/DEBUG` turns it off by default) does fold two implementers' methods whose code is
  the same, but each vtable's last slot points at its implementer's own type
  record, a private constant in the object's plain `.rdata` (no COMDAT, no
  `unnamed_addr`), so no two vtables' bytes are the same and neither are folded,
  and no two records are either. A record moved into a COMDAT of its own, or given
  `unnamed_addr`, would let two implementers whose methods fold share a vtable, and
  `v is Circle` say yes of a `Square` (`module_downcast_icf` holds it).
- **Every Cone object links into one image.** Congo links a program's packages
  statically, a library being an object (`tools/congo/README.md`), and `conec`
  makes no shared library, so no second image holds a second copy. A Cone package
  built as a DLL or shared object would break the comparison, and identity would
  then have to compare something stable instead, such as the type's mangled name.

**A plain function has a vtable of its own for a callable trait** (`fnSigCallTrait`,
[closure](../nodes/closure.md), "A callable used dynamically"). A reference to a
function converts to `&<fn(sig)` with the function's code pointer as the data
pointer, and `genlFnStubVtable` builds, once per trait and object (`Vtable.llvmfnvtable`,
`nameVtableStub`), the vtable of its one slot: a stub of the slot's type that calls its
erased first argument, as the function type `genlType` gives the signature, with the
remaining arguments, and a null type record. A callable trait is in no module's nodes,
and no struct is registered as its implementer for a function.

**A vtable may contain itself**, through a slot whose method takes or returns a
virtual reference to the same trait (`fn cmp(self: &, o: &<Self)`). So `genlVtable`
creates the vtable struct and the fat-pointer struct as named types and stores
both on the `Vtable` **before** it types any slot. A slot that names the trait's
virtual reference then gets that stored type, whose vtable body is still empty
and is filled in once every slot is typed, the same way a struct that points to
itself is built. The same cycle runs through the symbol pass: declaring such a
method types its signature, which builds the vtable, which asks for the symbol
of every method in its slots. So `genlGloFnName` types the signature first and
checks again whether the function has been declared before declaring it.

**A vtable's implementers are measured after the type that reached it, not
inside it.** Each implementer's vtable global holds byte offsets into the
implementer (its virtual fields) and its type record, which holds its size and
alignment. A trait's virtual reference is reached from the middle of a struct's
fields, and the struct may be one of the trait's implementers (`struct One is
Show {first: Uni[Show]}`, or a field's field holding one) whose body is still
unset there. Measured then, it has size 0, and LLVM caches a struct's layout
the first time it is asked, so every later allocation of it is a block too small
for it. So `genlVtable` builds the two types at once but, while `genlType` is
generating a type, queues the vtable, and `genlType` builds the queued vtables'
globals (`genlVtableImpls`) once its outermost type and its pointees are done.
Outside type generation `genlVtable` builds them at once, and a coercion or
match calls it every time, so whatever it reads is whole. An implementer's
global is added before its contents are worked out, since its type record may
generate a finalizer whose code asks for the same vtable.

**Which vtable a tag names is found two ways, and the tag values decide.** Where
every variant's tag value is its position in `derived`, the tag indexes the list
directly — one GEP and one load. A pinned value breaks that, since the list has one
entry per variant and `Red = 0xFF0000` would index far past the end, so the sparse
case is a chain of `select`s comparing the tag against each variant's value with the
last as the fall-through. The tag came out of a value of the enum, so no default arm
is reachable; and because it is selects rather than branches, nothing about it
depends on where the coercion sits. `genlTagsIndexVtables` is the test,
`genlVtableForTag` the chain. A trait pattern's conversion (`FlagTraitBind`) has a vtable for
the variants that comply only, and the chain skips the others: a tag of one of them cannot reach
the arm that makes the conversion.

**A slot a folded method fills holds a thunk** (`genlVtableThunk`). Through the
fat pointer the concrete type is erased, so the shift from the object to the
field the method was folded through cannot happen at the call site; the thunk
is a function of the slot's own type that shifts the receiver one hop per field
on the recorded path (`VtableImpl.foldpaths`) — a `structgep` for a field held
by value, a load for one held through a reference — and tail-calls the method.
It is internal with a COMDAT like any definition, spelled by `nameVtableThunk`
after the type, the trait and the slot, and nothing in the language can name it.
The vtable's shape and the virtual call are untouched; a slot a declared method
fills is the bitcast it always was, and a folded field fills no slot.

### The allocation header

`genlRefTypeSetup` builds, per interned reference type, the first time an
allocation or a region header asks for it (generating the reference's own type
does not, since that would generate the pointee inside whatever holds it):

```
%refstruct = type { <region>, <perm>, <value> }   ; RegionField, PermField, ValueField
```

Verified for `Rc[mut, T]` of an `i32`:

```llvm
%void      = type {}
%rc        = type { i64 }
%refstruct = type { %rc, %void, i32 }    ; 16 bytes
```

**The reference value points at `ValueField`, not at the allocation base.**
`genlallocref` GEPs to that field and hands the result out. So the header sits
*before* the payload and the reference cannot see it.

What follows from that:

- **A region method is handed the header, found from the layout.**
  `genlRegionHeader` steps back from the value pointer, a GEP over `i8`, by
  `LLVMOffsetOfElement(structype, ValueField)` bytes — 8 for `Rc`, 0 for `Uni`,
  16 for a region with a `{usize, u32}` header; for `Uni` the header is the
  value pointer itself, and no instruction is emitted. Every call of `aliasRef`, `dealiasRef` and `free` goes through it, so a
  wider header or a permission with state moves the value and the header with
  it. The optimizer folds the byte step and the region's field GEP into one
  constant offset: for `Rc` the same address the count has always had.
- **A lock permission's lock is the header's `PermField`.** A borrow through
  `Arc[Mutex, T]` calls the lock's acquiring method on it as its guard is made
  (`genlLockAcquire`), and the guard's release calls the giving-back one first
  (`genlRegionDealiasPart`), both reaching it from the value pointer as a region
  method reaches the header ([references](../nodes/references.md), "Lock
  permissions"). **The count of a guard's copy comes after the checks** where
  nothing can run between them (`genlLockGuard`): the copy's `Rc.aliasCheck`
  (overflow, answering the count, which is told to LLVM to be at least 1), the
  lock's acquire, then `aliasRef`, so no store stands before the lock's panic
  and LLVM deletes the raise and its restore. It applies only to core's `Rc`
  with core's `Rwcell` (`eachIsCore`): `Arc`, `Mutex`, `Rwlock` and a lock a
  program writes take the count first, since their acquire may wait or run any
  code, and that code may drop the owner. A guard's type lays its permission
  out as the lock
  (`genlType`'s `PermTag` arm), so its header is the lock-managed one's. A
  hidden local guard is released at its borrow's last use by a statement flow
  put there (a `DropFlagNode` flagged `FlagLockGive`, `genlDealiasNode`): the
  guard's release, run if its drop flag says it holds its value, and the flag
  set empty, so the scope's end and every exit, which find the flag
  (`VarSeamHeld`), release it only where that statement did not run
  ([Flow](flow.md), "A lock's guard gives its lock back").
- **An owning virtual reference is the fat `{ptr, ptr}` value, and its concrete
  type is read from the vtable's last slot.** `genlRefPtr`, at the entry of
  `genlRegionDealias` and `genlRegionAlias`, takes word 0, the object, so every
  release site — scope exit, a `RefCountNode`, `genlStore` — hands over the
  value as generated. Its type has no `typeinfo`, so `genlOwnerHeader` steps back by the
  region and permission's size rounded up to the `align` of the implementer's
  `TypeRecord`, loaded through word 1 (`genlVirtHeader`; nothing is loaded for
  a `Uni`, whose header is empty), and its death calls the record's `finalize`
  on the object (`genlVirtFinalize`) where a plain reference's calls
  `genlFinalizeAt`.
- **An enum variant's allocation is laid out at its enum's alignment, and so is
  its record.** A virtual reference reaches a variant through its vtable, which
  the tag picks, so the offset `genlVirtHeader` computes from the record's `align`
  must be the one the allocation used, whether the owner was made as the enum or
  as the variant. `genlAllocAlign` answers the variant's alignment as its enum's
  (never less than its own), for the record (`genlTypeRecordOf`); and
  `genlAllocValueType` gives the value field a zero-length array of the enum before
  the variant where the enum is the more strictly aligned, which puts the value at
  the same offset (`genlRefTypeSetup`). A variant allocated alone therefore takes a
  little padding. The same offset is why an owner narrowed to a variant is the same
  pointer ([cast](../nodes/cast.md)).
- **An owning reference to a body that carries its length is the fat `{ptr, usize}`
  value, and its header is as constant as a thin one's.** The element type
  stands in the allocation's value field (`genlRefTypeSetup`), since the body has
  no size, so the header sits a fixed offset before the first element, found
  from word 0 by `genlRegionHeader` with no record read. The allocation asks
  `alloc` for that offset plus `count * sizeof(element)` and copies the view's
  elements in (`genlallocref`); the owner's death finalizes the elements, where
  they need it, in a loop over word 1, and then frees the header
  (`genlRegionDeath`).

**The release routines call the region's methods and know no region.**
`genlReleaseOwning` is one owner going away: `genlRegionDealias` calls the
region's `dealiasRef` and branches on its `bool` to the death. A region without
`dealiasRef` goes straight to the death when it is `Move` (single owner,
`regionIsMove`), and emits nothing at all otherwise: that value never dies by an
owner, whether its copies are counted or free. The death,
`genlRegionDeath`, runs in two steps: the value dies in place
(`genlFinalizeAt`), as a value on the stack does at its scope's end — for a
single reference the value it points at, for a virtual reference through its
record's `finalize` — then
the region's `free` if it has one.

**In a release build the death is a cold function, the decrement stays in
line** (`genlDropSlow`). After `dealiasRef`'s `bool`, a plain thin reference
(not fat or virtual, not a guard, not a release of a value moved out of in
part) calls `cone.dropslow.N(ptr)`, an internal `noinline cold` function made once
for each region and pointee type in the object, whose body is `genlRegionDeath`.
So a release is a decrement, a compare and one call on the rare branch, however
large the pointee's own drop is; a drop of a type holding such a reference is
then small enough for LLVM to inline even where its instance is shared
(`linkonce_odr`), which is what keeps a shared instance's drop from being called
on every decrement. The recursion of a chain of counted links is not flattened:
each link's death still calls the next's inside its own, one `dropslow` frame
deep per link. Debug builds keep the death in line.

**One routine is a value's death in place, whatever its type**
(`genlFinalizeAt`), and every death reaches it: a local's at its scope's end
(flow lists the variable, or for a struct or an enum a call to its drop), a
region value's before its `free`, a field's inside its holder's drop, a
module's global when it is assigned over (never at the program's end,
[module](../nodes/module.md), "Init and final"), and the
`finalize` intrinsic. An owning reference is released (`genlReleaseOwning`). A
struct or an enum calls its drop, which is the whole death, its owners' release
included. A tuple finalizes each element that needs it, in order, each reached
by its address (`StructGEP2`). A fixed-size array finalizes each element in
element order, first element first, as a struct's fields die in field order,
in a loop (`genlEachElem`): the release pipeline unrolls a loop where that
pays, while no pass rolls code written out back up into a loop. A type for which `itypeNeedsFinal` is false generates
nothing. The drop call recasts the value's pointer to the drop's parameter
type (`genlCallDrop`), since a variant laid out as a nullable pointer is reached
through a pointer to its enum.

**A store releases what it replaces** (`genlStore`), after the new value is
evaluated and before it is stored: an owning reference, or a tuple of owners
only, through `genlReleaseOwning`, as always; anything else with a death dies
in place (`genlFinalizeAt`). Not where flow found the target held nothing
(`FlagFirstAssign` on a variable, `FlagPartNoPrior` on a part of a local's own
value). A place reached through a raw pointer is taken to hold a value too, a
finalizing one included (`mem.writeRaw` is the write for memory that holds none);
so is a place reached through a reference.

**Drop flags.** A variable flow gave `VarDropFlag` has an `i8` slot of its own,
`<name>.held` (`genlDropFlagBegin`), stored where the variable begins: `1` at a
declaration with a value or a parameter's entry (a function's, an inline
body's), `0` at a declaration without one. Where its value arrives or leaves
the slot is stored again (`genlDropFlagSet`): `1` after a store over the whole
variable (`genlStore`, a left assignment), `0` or `2` at a name use flow marked
as a move out of it or out through it (`genlDropFlagUse`, from `genlTerm` and
`genlAddr`; a match's binding's move clears the matched value's variable's
flag). A release that depends on it — a `DropFlagNode` in a release list, a
store's old value under `FlagDropTest`, a `HollowNode` with `test` — loads the
slot, compares it with the state it runs in, and branches round the release
(`genlDropFlagIf`, `genlDropFlagEnd`). A release build's optimizer keeps the slot
in a register and folds each test where one path's value is known.

**A drop the compiler gives a type is built here, not lowered**
(`genlTypeDrop`, reached from `genlFn` for a function `structIsGeneratedDropFn`
recognizes). A struct's (`genlStructDrop`, for the function `structSetDropFn`
made) runs the calls its block holds — the type's own `final`, then, for a
variant keeping its enum's, the enum's — then finalizes each field that needs
it in place, in field order, then releases each owning reference a field holds,
in field order: the ruled order, `final`, fields, owners [Jon 26 Sep]. A
variant laid out as a nullable pointer is only its reference, so its drop loads
the value itself as that reference and releases it. An enum's
(`genlEnumDrop`, for the function `structSetEnumDropFn` made, which has an
empty block) reads the tag through the enum's own layout and switches on it;
each variant with anything to do is a case, which recasts the pointer to the
variant and finalizes it in place — the variant's drop. A variant with nothing
to do has no case, and the default leaves. The nullable-pointer layout has no
tag: the value is the one variant's reference, tested against null. No
expression places a generated drop's calls, so in a debug build each is placed
at the type, where a call without a location would fail verification.

**A value taken apart by a field list** (`genlDestruct`, `DestructTag`) is
generated whole, each named field is read out of it with `extractvalue`, and the
fields not named that need finalizing end with the statement: each is handed to
`genlDiscard`, as a `_` target's value is. The statement finalizes its temporaries
newest first, so they are kept in the **reverse** of the order the value's own drop
would have used (`genlStructDrop`'s: the fields that finalize and are no owning
references in field order, then the owning references in field order; a tuple's,
element by element), and they die in that order. A variant laid out as a
nullable pointer is only its reference: the one nameable field is the whole value,
and nothing else is left.

**A copy of a value holding counted references its death releases** (flow's
`flowHeldCounted`: a struct, an enum, a tuple or an array holding one, however
deep) reaches `genlAliasHeld` from the `RefCountNode`: the copied value is
stored to a slot and walked as its death would walk it — each field of a
struct, the variant an enum's tag picks, each element of a tuple, each element
of an array in a loop — calling `aliasRef` on each counted reference there. A
tuple's `RefCountNode` counts per element, and an element holding counted
references rather than being one is stored to a slot and walked the same way.

**A hollow death** (`genlHollowDeath`) is the death of a value that, or an
element of which, was moved out through its sole owner (flow's `HollowNode`).
`genlHollowRelease` turns each recorded move into a path of steps outward from
the variable (`genlMovedPath`: dereferences and element indexes — never a field
access, since nothing moves out of a field), and the owner goes away through
`genlRegionDealiasPart`, the same `dealiasRef` question with the hollow death in
place of the death. That runs no finalizer for the value, releases what is left
(`genlReleasePart`), then calls `free`. A path that ends at a value moved all of
it out, leaving nothing to release; one that runs on through an owning
reference (`**b`) makes that reference's own death hollow in turn; one through
an array element finalizes none of the array, since which elements are left is
not tracked: the ones that did not move leak rather than one being finalized
twice. A slice's elements are not walked, for the same reason.
`genlRegionAlias` calls `aliasRef` once per owner a `RefCountNode` adds — written
out in line up to `RegionAliasUnroll` (16), a loop beyond, since calls written
out fold together in either pipeline, while a loop of them folds only where the
release pipeline chooses to unroll it. Core's methods are
`inline`, so each call is the method's body pasted at the site
(`genlFnCallInternal`); after optimization `Rc`'s and `Uni`'s events are the
instructions the compiler used to emit itself.

**A type record is a constant, one per type in each object**
(`genlTypeRecord`), built the first time a region's `alloc` asks for one
(`genlallocref`, where `regionAllocTakesRecord`), `mem.typeRecord[T]()`
names one, or a vtable is built for `T` (`genlVtableImpl`), and found again by type (`itypeIsSame`) from a list on the
generator's state. It is a private global `cone.tyrec.<n>` of core's
`TypeRecord`, whose layout the compiler checks as it builds the first — two
`usize`, a function pointer of `fn(p: *u8)` and one of `fn(p: *u8, mode: u32)`, a
`u32` — and fills with the value's ABI size and alignment (as `mem.sizeof` and
`mem.alignof`), its finalizer, its trace, and flags (bit 0, `itypeNeedsFinal`;
bit 1, `itypeHoldsTraced`). The finalizer of a type that finalizes is a
private function `cone.tyrec.final.<n>` whose body is `genlFinalizeAt` on its
parameter, and the trace of a type holding a traced reference is a private
function `cone.tyrec.trace.<n>` whose body is `genlTraceAt` on its two
parameters; each is generated on the spot by `genlTypeRecFn`, with the
generator's per-function state set aside around it, as `genlFn` does, and in a
debug build has a subprogram and a location at the type, since the calls it
makes (an `Rc` owner's inline `dealiasRef`, a region's inline `mark`) need one.
The finalizer of a type with nothing to finalize points at one private
do-nothing function, `cone.tyrec.nothing`, and the trace of a type holding no
traced reference at another, `cone.tyrec.untraced`, so no slot is null. The
record is remembered before its functions are generated, so one that asks for
records, its own type's among them, finds them. Being private, two objects hold
two records of one type; nothing compares records across objects.

**A trace walks a value statically and completely** (`genlTraceAt`, the body
of a record's trace and the expansion of `mem.trace`): for every reference into
a region declaring `Traced` that the value holds inline, it loads the reference
and, where it is not null, calls the region's `mark` with the header
(`genlRegionHeader`), the slot the reference is stored in (the address the trace
loaded it from, so a collector that moves the value can rewrite it) — and, where
`mark` takes them (`regionMarkTakesContext`), the reference's permission, a
constant (its `PermNode` flags), and the mode the trace was called with. It
passes through an owning reference of a region that is not traced to a value
that needs tracing (`genlTraceThrough`): where the region declares `visit`, it
is called with the header and the mode and the value is traced only if it answers
that this is the first time, then the value's type's own record's trace is
called on it (called, not expanded, so a type reaching itself through an owner
traces in a finite function). It runs the `gcTraceElements` of a value of a type
declaring `GcTraceElements`, a cursor run until its `next` gives nothing, tracing
each reference given as a value of the element type is traced (`genlTraceElements`), and traces
an `Erased` value by its record's own trace (`genlTraceErased`). It reaches a struct's
fields and a tuple's elements that hold one (`itypeHoldsTraced`), each element
of a fixed-size array whose element type does, in a loop (`genlEachElem`), and
the variant an enum's tag picks, by a switch, as `genlEnumDrop` dispatches; the
nullable-pointer layout, which has no tag, is its one reference — and so is a
variant of such an enum held as itself (`*t` for `t: &Some[Gc[T]]`, a birth),
whose layout is its enum's (`genlTraceNullableVariant`). It stops at
every borrow and every pointer: the placement rules keep a traced reference
from hiding behind them. It does not share the finalizer's walk, which finalizes
an owner's value where the trace passes through it to find what it holds.

**An allocation runs in one order, in every region** (`genlallocref`): the
value init's arguments are evaluated (`genlNewArgs`; for the implicit init,
the struct's literal, and for a finished value, `Rc[i32](5)`, the value
itself, moved); then `alloc`, and its null check; then the region's `init` and a lock
permission's fill their parts of the header in place, each called with its
part's address as its `self`; then a declared init fills the value's part in
place (`genlNewFill`), or the value made or finished is stored there, no
value init running, or an array's contents (`FlagAllocFill`, the literal
not evaluated before `alloc`) fill it in place, element by element and run by
run (`genlArrayLitInto`), each value evaluated then; then the reference
goes to its destination. A declared init fills in place in three other places:
a local it initializes, a construction written raw,
`mem.writeRaw[T](p, T(...))`, whose init is called with `p` as its `self`
(`genlFnCall`) -- how an actor's state is made in its block, so that its init
runs on the state where it stays -- and the argument of an inline function that
writes its parameter that way (next). A `trynew`'s contents are therefore evaluated only
on the path where the memory was had. A traced region's `alloc` may collect, so the
arguments' traced parts are births ("Roots", below), rooted while it runs.
And `alloc` links the new block into the collector's heap, where an `init`
or a value of the contents that allocates may run a collection step around
it: so before anything else runs, the value's part is zeroed when its type
holds a traced reference (`itypeHoldsTraced`; an array by a `memset`, never
one aggregate store), and the block is rooted in a slot of its own
(`filling`), which a step finds it through, its fields null or filled. The
init's stores into it take the write barrier, as any store through a
reference does, and so does each element the contents store, since the next
element's value may run a step. A value made before `alloc` and stored whole takes the
barrier only where a region's or permission's `init` ran in between, since
otherwise nothing can have marked the block yet. Once filled, the slot is
nulled and the reference becomes the allocation's birth, or the local it is
given to, so the block lives no longer than its owners.

**A construction built where an inline function puts it**
(`genlDeferCall`, `genlInlineParm`). An inline function that takes room and
then moves its parameter into it, as an arena's `alloc` does (`mem.writeRaw(at
as *T, value)` after the room is taken), would be handed `T(...)` as a
value built in a temporary and copied. Instead the call evaluates its
arguments in order, the construction's own included (`genlNewArgs`), and leaves
the construction itself waiting: the function's parameter is a
`GenDeferredParm` while the expansion's body is generated, with no value stored
in it. The body runs up to its write, and `genlFnCall`, finding the write's
value to be a waiting parameter, calls the init with the write's address as its
`self` (`genlNewFill`), as it does for a construction written there. The room
is therefore taken after the arguments and before the init, and nothing is
copied. A parameter waits only if its function says so by what it does with it
(`genlInlineParm`): the parameter's one use (`VarDclNode.nuses`, counted by type
check) is the value of a `writeRaw` that is a statement of the function's own
block, reached through no branch or loop (`genlStraightUse` looks through calls,
casts, declarations and the function's final return), in a function with no
return before its end, or an argument to
another inline function whose parameter waits in turn, as `DynArena.alloc`
passes its parameter to `Arena.alloc`. A construction whose type holds a traced
reference does not wait, and neither does one on a GPU target or in a split
method. A waiting parameter used anywhere else is built in its own storage at
that use (`genlVarSym`), so a function that reads it first sees a built value;
one never written is reported (`errorUnreachable`) rather than left unbuilt.
A value that is not a construction by a declared init (a struct literal, a
variable, a finished value) is passed as before.

`Uni` and `Rc` are declared in Cone source in the core package,
`packages/core/src/core.cone` ([What a region is](../nodes/module.md)). Their
`alloc` and `free` call core's `RawBlocks`, the raw blocks layer, which `conestd`
defines (`rawblocks.cone`: `cone_rawBlockAlloc`, `cone_rawBlockResize`,
`cone_rawBlockRelease`, each a forward to `libc`'s `malloc`, `realloc` or `free`;
`cone_rawBlockAllocAligned` and `cone_rawBlockReleaseAligned` forward to `libc`'s
`alignedAlloc` and `alignedFree`, a pair of their own,
`libc`'s ordinary `extern` declarations, which `core`'s import of `libc` puts in
every compile). A program's own declaration of `free` meets `libc`'s as any two
declarations of one C name do (`genlClaimSymbol`). `conestd` also supplies stdio
and the head of the roots' chain and its walk (below), and no allocator of its
own.

### Roots: the shadow stack

**Every function holding a collected reference on its stack links a frame of them
into one chain** while it runs, so a collector can find every live one:
`mem.traceRoots(mode)` is a call to conestd's `cone_traceRoots`
(`packages/conestd/roots.cone`), which walks the chain from its head,
`cone_gcframes`, and calls each root's record's trace. A **root** is a stack
slot whose type holds a collected reference (`itypeHoldsRooted`: a traced one,
`itypeHoldsTraced`, that is not into an `ActorLocal` region, as
`itypeHoldsCollected` finds), noted as it is made (`genlRootNote`, on
`gen->roots`). A type holding only actor-local references (an `ActorGc`'s) is
no root, and a function holding nothing else has no frame: the actor's collector
finds them from the actor's state and its parked records and scans no stack. A
type holding both kinds has its frame, for the `Gc` part. Core's `Erased`
holds a collected reference wherever a traced region that is not `ActorLocal` is
declared (`regionCollectedAnywhere`), and so is a root there only. Only the
roots ask this: the type's trace, its record's Traced flag, a parked record's
traced fields and `holdsTraced` still ask `itypeHoldsTraced`.

`itypeHoldsRooted`, `itypeHoldsCollected` and `itypeHoldsTracedPlaced` are one
walk (`itypeHoldsWalkAt`), which remembers every struct it has been into,
however many the type reaches (`ItypeSeen`, `itype.c`), so a "holds nothing"
always comes from having looked at all of the type. A walk that answers a
safety question has no limit it can stop at: where one must be bounded, its
answer at the bound is the refusing one.

- a **local's or a parameter's** alloca (`genlLocalVar`, `genlParmVar`, and an
  inline function's parameters, which are its caller's slots and so in its
  caller's frame); a match's binding by value has no alloca of its own, and so
  no root: it is the matched value's variable's slot (below);
- a **birth's**: a slot of its own for each site that makes such a value
  outside a local, stored as soon as the value exists (`genlRootBirth`, from
  `genlExpr`, whose switch is `genlTerm`), so that no collection during a later
  call of the same expression finds it only in a register. `genlIsBirth` says
  which: an allocation, a call's result, a load through a reference or
  pointer (a dereference, or a field or element whose address is reached
  through one: `genlAddrThroughRef`), the old value a swap or `<-` hands back,
  and a cast making a traced reference of something holding none. A value about
  to be given to a local skips its birth (`genlExprForLocal`: a declaration's
  value, and an assignment's to a variable whose old value's release does
  nothing), the local being its root. A birth slot keeps what it holds until
  its site runs again or its function returns: a little floating garbage,
  bounded by the sites. A borrow is never a root: what it borrows from is held
  by an owner that is, for at least the borrow's life.

Once the body is generated, `genlRootFrame` builds the frame of a function
with any root. One with none gets nothing, which is why a program with no
collected region generates exactly what it did before roots existed.

```llvm
@cone.roots.<k> = private constant { i64, [n x ptr] } { i64 n, [n x ptr] [<each root's record>] }
%gcframe = alloca { ptr, ptr, [n x ptr] }       ; prev, map, each root's address
```

The **push** goes at the top of the entry block, after its allocas and before
anything the body does: every root zeroed (a collection may come before a local
is assigned, and a trace passes a null reference over), each root's address and
the map stored into the frame, the chain's head loaded into the frame's `prev`,
and the frame stored as the head. The **pop**, that loaded head stored back,
goes before **every `ret`**, found by scanning every block's terminator rather
than by trusting the return sites: a `return` from inside loops and nested
blocks, and the function's end, all leave through one. `break` and `continue`
stay in the function and need none; a panic aborts, so nothing unwinds past a
pop. The map's records come from core's `TypeRecord` (`genlTypeRecordOf`,
handed `typeRecordStruct`). A record's own finalizer and trace are functions
`genlTypeRecFn` builds mid-function, which root themselves the same way and set
the function's roots aside around them (`genlRootsSave`, `genlRootsRestore`),
as `genlFn` does for its own. Every root is an alloca whose address is stored
into memory, so `mem2reg` never promotes it and no pass can shorten its life;
LLVM's inliner moves an inlined callee's frame into its caller with its push and
pop. The head of the chain, `cone_gcframes`, is thread-local (the compiler declares
it so, `genlRootChain`, as conestd defines it), so each thread, a worker running
actors among them, links the frames of its own functions and
`cone_traceRoots` walks the calling thread's. An actor's own collector scans no stack: its
region is collected between messages, when its thread has no frame holding one of its
references, and the frames pushed meanwhile are the thread's own.

Where a **safe point** would go — a check whether to collect, rather than
collecting inside `alloc` — is at a frame's push, where every parameter is
rooted and nothing else is yet, and on a loop's back edge (`genlBlock`'s branch
to `blockbeg`) for a loop that calls nothing. Nothing emits one yet.

### The write barrier

**After every store of a traced reference into memory that is not a local,
the reference goes to its region's `writeBarrier`**, where the region declares
one (`regionHasBarrier`). A collector that marks while the program runs needs
it: a store could otherwise put an object it has not reached into one it has
finished with. The barrier is keyed on **what was stored**, never on the
container, so a store through a borrow — which cannot know what it points
into — gets it as surely as one through a `R` reference.

- **Where.** `genlStoreBarrier`, after each store an expression makes: an
  assignment's (`genlStore`, a parallel assignment's each), `:=`'s, and each
  half of a swap. The destination is memory other code can reach when
  `genlAddrThroughRef` says its address is reached through a reference or a
  pointer — a dereference, a field or element of one, a slice's element, a
  virtual reference's field — and the barrier goes only there. A variable, a
  field or element of a local value, and a parameter get none: they are roots,
  which a collector traces again, uninterrupted, before it ends a mark. An
  allocation's store of a value made before its `alloc` gets none unless a
  region's or permission's `init` ran between them: a new object nothing has
  run beside cannot have been finished with. A declared init's stores into
  its `self` are stores through a reference, and get it. `mem.writeRaw` gets it
  too, for the value it wrote: a collection's push of a reference into its
  block is such a store. `mem.moveRaw` gets none, and is for moves inside one
  container only (a shift, a swap, a merge through a scratch block): a collector
  traces a container whole (`propagateOne`), so a reference moved within it is
  neither hidden from a collector that has finished with the container nor from
  one that has not. A move from one container into another (`appendList`,
  `appendSlice`, the parallel builder's piece join) hides a reference from a
  collector that has marked the destination but not the source, so it uses
  `mem.moveRawInto`: the same block move, then `genlBarrierAt` over each of the
  `count` values now at the destination, in a loop, emitted only where the
  element type holds a reference into a region with a `writeBarrier`
  (`itypeHoldsBarriered`); for any other element type it is the plain block move.
- **What.** `genlBarrierAt` walks the value just stored, at its destination,
  with the trace's walk (`genlTraceWalk`), handing each reference into a
  region with a `writeBarrier` to it as the header of what it points at
  (`genlRegionHeader`), and passing over a null one: a reference itself, each
  such field of a struct, element of a tuple, element of a fixed array (in a
  loop), and the fields of the variant an enum's tag picks. It descends only
  into parts holding such a reference (`itypeHoldsBarriered`), so a type
  holding none emits nothing — every type, in a program with no traced region,
  which is why such a program generates exactly what it did before barriers
  existed. The walk is shared with `mark`'s: the same routines, the method
  chosen by a flag set around the walk (`genlTraceBarrier`), cleared around a
  trace generated while a barrier walks.
- **The call** is an ordinary region method call (`genlFnCallInternal`), so an
  `inline` `writeBarrier` is expanded at the store: the `collector` package's
  tests a flag in line and calls out only while it is on: while marking, and
  between collections when it runs generationally. The method must
  not collect: no birth slot holds what a swap or `:=` hands back until the
  barrier has run.

## 4. Pointer levels

This is what the CLAUDE.md warning is about. The conventions:

| Value | LLVM level |
| --- | --- |
| a local or parameter (`var->llvmvar`) | **pointer to** its type — always an alloca; a match's binding by value (`flowMatchInPlace`) shares the matched value's variable's, read through the variant's type, which every variant, padded to the enum's size, allows, as the conversion to the variant reads it (`genlLocalVar`) |
| `genlExpr(nameuse)` | the loaded value |
| `genlAddr(x)` | pointer to `x`'s type |
| `&T` value | a `ptr` to the `T` |
| `&Array[T]` value, `&<Trait` value, a reference whose target carries its length (`&str`, `Uni[str]`) | an **aggregate value**, not a pointer |
| owning reference value | a `ptr` to the `T`, **past** the header |
| allocation base, the region's header | `ref` stepped back by the value's offset in `%refstruct` (`genlRegionHeader`) |
| vtable field slot | an `i32` **byte offset**, applied to the object pointer as a GEP over `i8` |
| vtable method slot | reached by `structgep` **then load** |
| vtable record slot (last) | a `ptr` to the implementer's `TypeRecord`, `structgep` then load |

**What a pointer points at is never asked of the LLVM pointer.** Every load,
GEP and call names the type it reads, steps over or calls, and that type comes
from the Cone type: `genlPointee` for what a reference, pointer or slice points
at, `genlAddrType` for what `genlAddr`'s address points at, the function's own
signature for a call, and `genlVtableSlotFnType` for a call through a vtable
slot. LLVM's pointers are opaque: a pointer is only `ptr`, with no element
type to ask, and the bitcasts between pointer types generation still emits fold
away as they are built. So a load or GEP one level off is not even an LLVM type
error: the verifier accepts it. `genlAddrType` reads through a dereference to the reference's
own pointee rather than the dereference's type, because a dereference the
compiler builds itself — a synthesized drop's — carries no type.

Concrete hazards, each of which has been gotten wrong here before:

- **A struct's drop must load after `StructGEP`.** The GEP gives the address
  of a ref-typed field; the release routines want the reference the field holds,
  so `genlFinalizeAt` loads it.
- **`genlAddr`'s array index uses `genlAddr(objfn)` for an array but
  `genlExpr(objfn)` for a reference to one.** An array *is* memory; a reference
  *holds* the address. One level apart, same GEP shape.
- **An aggregate with no memory gets a temporary.** An index needs its array's
  address and a field its container's, so `make().m[1]` asks `genlAddr` for the
  address of a call's result. Its `default:` arm stores an array, struct or
  tuple value into an unnamed alloca and returns that; any other value there is
  `ErrorUnreachable`. Writing into or borrowing such a temporary is refused at
  type check, so the alloca is only ever read.
- **`genlRegionHeader` steps back in bytes, a GEP over `i8`**: a GEP over the
  value's own type would scale the offset by the value's size.
- **A struct field read and a field address are different instruction
  sequences, chosen by `FlagBorrow`** — not by context. Without the flag,
  generation loads the *whole aggregate* and `extractvalue`s, except through a
  dereference (`self.cnt` in a method, `p.x` for a reference `p`), where it GEPs
  to the field and loads it alone: a store to the field and a later read of it
  are then the same address and type, which `GVN` forwards and which an
  aggregate load would hide. With the flag, it GEPs. Getting the flag wrong is
  not a type error.
- **Mutating intrinsics take self as an lvalue pointer; non-mutating ones take a
  value.** The switch for the intrinsics built in C dispatches on the LLVM *type
  kind* of argument 0, so both land in the same branch and are told apart only by
  which intrinsic it is. What that pointer points at — a number to add to, or a
  pointer to step — is read from argument 0's Cone type, which `genlFnCall`
  passes down as `selftype`. The intrinsics declared in core never reach that switch:
  `genlDeclaredIntrinsic` decides each by its kind and its instance's Cone type
  ([intrinsic](../nodes/intrinsic.md)), and a new intrinsic goes there, never
  into the LLVM-type switch. An atomic one is taken before either, in
  `genlFnCall`, by `genlAtomicIntrinsic`, since its orderings are the call's
  arguments rather than its instance's.
- **A shift is a compare and a select, never a bare LLVM shift.** Cone's `<<`
  and `>>` are defined for every amount: the width or more gives 0, or the sign
  for `>>` on a signed integer, the amount read unsigned so a negative one is
  past the width too (`doc/manual/guide-numbers.html#shift`, "Shift operators"). LLVM's
  `shl`, `lshr` and `ashr` by the width or more are poison, so `genlShift`
  compares a run-time amount with the width and uses the shift's result only
  below it (a signed `>>` instead clamps its amount to width - 1), and writes no
  compare for a constant amount. The optimizer removes the compare where it can
  prove the amount below the width (`n & 63`, `core_genllvm_shift`). An LLVM
  shift written for a Cone shift anywhere else brings the poison back; the
  masked shifts, whose amount is masked first, are the one other place one is
  written (`genlBitIntrinsic`).
- **`genlRecast` picks by generated LLVM kinds, not Cone tags** — deliberately,
  because a reference is not always a plain pointer once fat pointers are in
  play. A raw pointer recast as a thin reference (a borrow, or an owning
  reference that is one pointer too) is followed by `llvm.assume(ptr != null)`
  (a reference is never null; a null cast there is undefined, and the null tests
  around it may go): `Option[&T]` is the pointer with null as `None`, and
  without it a loop over `ListIter.next` kept a null test of `ptr + i` at every
  step and stayed scalar (`collection_listiter_nonnull`, row 1532).
- **`genlAddr` and `genlExpr` must test the same tag for a tuple element.** Both
  test `ULitTag`, because `fnCallLowerIntField` leaves the index as the
  `ULitNode` the source wrote; `UintNbrTag` is that literal's *type*. `genlAddr`
  tested the type, matched nowhere, and — with the assert beside it compiled out
  — fell into the next case and read the node as a string literal, which is what
  made `&t.0` segfault.

## 5. What generation assumes

Everything below is required, unchecked, and fatal if violated.

- **Every expression node has a resolved, non-NULL `vtype`.** `--checktree` is
  the only thing that looks; generation reads the hole and faults.
- **No `UnknownTag`, `QuesTag`, `TupleTag`, `StarTag`, `NameUseTag`,
  `LifetimeTag` or `BorrowRegTag` reaches `genlType`.** `unknownType` is legal
  as a *block* type meaning "no value", never as a type to generate.
- **Macros expanded, generics instantiated, overloads resolved.** `genlFn`
  asserts the node is a concrete `FnDclTag`: an overload name is a namespace
  binding that selection replaces long before generation.
- **Operators are already calls** bound to a declaration whose body is an
  intrinsic or a block. Generation has no operator concept.
- **`each` is already a loop block with a synthesized step.**
- **Flow ran.** Everything about memory arrives already decided;
  [Flow Analysis](flow.md), "What generation relies on", is the contract.
  Without it nothing is ever released, and there is no fallback.
- **Field indices, vtable slot indices, tag numbers and parameter positions are
  correct.** All are consumed without validation.

**An impossible state is reported, not assumed away.** The documented build is
`Release`, which defines `NDEBUG`, so an `assert` is not a trap there. Every
site that means *unreachable* calls `errorUnreachable`, which reports
`ErrorUnreachable` against the node — with its instantiation trace — and exits
`ExitGen`. The ordinary value asserts scattered through generation are still
asserts and still compiled out; do not add one expecting it to catch anything
shipped.

## 6. Statements and expressions

**Basic blocks are created only when needed.** A non-loop block with at most
one break emits its statements straight into the current block. A loop, or a
block with several breaks, gets a `blockend`, a `GenBlockState` pushed on a
fixed 256-deep stack, and a phi at the end over the accumulated values.

Phi predecessors are always recorded as `LLVMGetInsertBlock` at the moment of
the branch, never the block generation was positioned in — evaluating a
subexpression may have emitted branches of its own and split the block.

`if` builds `endif` first, then per arm a next-condition block and a body
block. An arm whose path a jump ended contributes no fallthrough and no phi
edge. `while` is not a generation concept: it arrives as a loop block
containing `if !cond { break }`.

**A jump ends the path where it is, and nothing is emitted after its
terminator.** A `return`, `break` or `continue`, and a call that does not
return, emit their terminator and then `genlEndPath`: generation goes on in a
fresh, unnamed block no path reaches, which `gen->unreached` remembers. LLVM
takes a block's last instruction as its terminator, so anything emitted after
a jump in the same block -- an arm's branch to `endif`, a loop's branch back to
`loopbeg`, a block's releases, the rest of an expression -- would replace the
jump, silently: `fn x(c: bool) i32 { if c { { return 7; } } 0 }` gave 0 for
`x(true)`, the `return` ending a plain block that the arm's block ends in. In
the block no path reaches, whatever still follows is dead code and harmless.
**Whether a path ended is the block the builder is at, not the last
statement's tag** (`genlPathEnded`: is it `gen->unreached`?), so a jump inside
a statement, however deep, counts as one that is the statement. `genlBlock`
stops generating a block's statements once its path has ended, skips that
statement's temporaries and its `dealias` (the jump finalized them as it
left), and emits no loop back edge; `genlIfArm` emits no branch to `endif` and
no phi edge; `genlReturn` and `genlBreak` do nothing more after a value whose
generation itself jumped away (`return { return 7; }`). A block whose path
ended answers `undef` of its type, for an expression it is part of
(`add(1, { return 7; })`) to go on with. Once the module is made,
`genlSettleUnreached` deletes each such block nothing was emitted into and
ends any other with `unreachable`; the block is unnamed because a name would
take a number from the function's count of the names it made unique, and so
rename every value named after it, although the block is gone.

**Every basic block ends in exactly one terminator, and generation checks it**
(`genlCheckBlockEnds`, in `genpgm` after `genlSettleUnreached` and before
anything else touches the module). A block with none, with two, or with one not
last is a compiler defect, reported (`ErrorUnreachable`) with the block and its
function, and the object is not made. LLVM's verifier says the same, but only
under `--verify`; this check runs on every compile.

Short-circuit `&&`/`||` are two blocks and a 2-way `i1` phi. `!` is
`xor i1 %x, true`.

**`FlagInline` functions are inlined by the Cone generator, not by LLVM.** They
get no symbol at all: their parameters become allocas at the call site and their
body is generated inline, as a block whose returns are breaks out of it. With
more than one return that block converges on a phi of the function's return
type, which type check stored as the body block's `vtype`. This is how the region allocator becomes a direct
call of the raw blocks layer's `cone_rawBlockAlloc` at each allocation. Having no symbol, one cannot be borrowed:
`borrowTypeCheck` refuses `&name` on an inline function (`ErrorInlineRef`), so
`genlAddr`'s function arm never meets a declaration without an `llvmvar`.

**A failed check is a cold call and `unreachable`** (`genlPanic`). The three
checks the compiler inserts — an index against its count, a slice's range
against its count, a region's `alloc` answering null — each branch to a block
of their own that calls conestd's entry for the failure (`cone_panicIndex`,
`cone_panicSlice`, `cone_panicAlloc`, in `packages/conestd/panic.cone`), handing
it the values compared (each a usize), the source file's name and the line,
and ends in `unreachable`. The entries are declared `noreturn`, `cold` and
`nounwind`, so the check costs the hot path a compare and a branch LLVM
expects never to take, and the call is laid out of line. Nothing joins back
from the failure block: the allocation's phi has one incoming edge, not two,
unless a `?` allocation's null path is one. WebAssembly links no conestd, so
there each failure is `llvm.trap` and `unreachable`. Nor has a GPU: there it
is a call to `cone.gpu.fail`, which a kernel turns into a record in its error
buffer and a return (section 7, "Compute entry points").

The file is the name without its folders (`genlSrcFileName`), a private
constant made once per file per module; `srcFile()` and `srcLine()` generate
the same constants where their call is, and a default value of either is a
copy of the call placed at the call taking it (`intrinsicSrcCallAt`, in
`fnCallFinalizeArgs`).

Bounds checks are emitted for arrays and slices, per dimension, against the
compile-time extent or the slice's count word. **A raw pointer index is not
bounds checked.**

**A call that does not return ends its path.** Type check makes a block that
ends in a call returning `Never` end in a `return` of that call
(blockTypeCheck), and `genlReturn` and `genlBreak` generate such a return, or
one of an `if` every path of which jumps away, as the value and then
`unreachable`, which ends the path (`genlEndPath`): nothing is released and
nothing handed back. `genlIf` leaves a branch whose path ended out of its phi,
and answers `undef` where no branch reaches the end. A function returning `Never` is declared `noreturn`.

### Temporaries

**A temporary is kept in a slot and finalized where its part ends.** Flow wraps
each in a `TempNode` ([Flow](flow.md), "Temporaries"). Generating one
(`genlTerm`, or `genlAddr` where its field or element is wanted) generates its
value, stores it into an alloca of its own (`genlTempKeep`) and pushes that slot
on `GenState.temps`, a stack in evaluation order; a `kept` one is generated as
its value alone, or, where its address is wanted, stored in its slot and never
finalized. The end of each part that makes temporaries finalizes those
it pushed, newest first, and pops them (`genlTempsEnd`), each as a local dies
(`genlFinalizeAt`), or hollow where flow noted a value moved out through it
(`genlTempRelease`, `genlMovedPath` walking to the node instead of a variable):

| Part | Where it ends |
| --- | --- |
| a statement | `genlBlock`, after the statement; for a `blockret`, and an inlined body's one `return`, after its value and before the block's `dealias`. In a block flagged `FlagKeepTemps`, an operator's rewrite ([Flow](flow.md), "Temporaries"), after its last statement only |
| an `if` or `else if` condition, and so a `while`'s | `genlIf`, once the condition is computed, before the branch |
| the right operand of `&&` or `||` | `genlLogic`, before the branch to the phi |
| an array's repeated value generated in a loop | `genlArrayRun`, each time round, after the element's store |

A part's end runs on the one path that reaches it, since every construct that
branches inside an expression is a part of its own, so the slot of every
temporary still on the stack is filled wherever its finalization is generated.
**A jump finalizes without popping** (`genlTempsJump`): a `break` or a
`continue` every temporary made since its target block began
(`GenBlockState.tempmark`), a `return` every one made since its function began
(`GenState.tempbase`), after its value and before its `dealias`; the
statement's entries are then dropped unfinalized, as nothing after the jump
runs. A function generated in the middle of another (a drop a death asks for)
starts its own base and leaves the stack as it found it.

**A `break`'s phi edge is recorded after its releases**, from the block the
jump leaves: a release (`dealiasRef`'s test) splits the block.

**A small aggregate is merged through a slot, not a phi** (`genlMergeSlot`).
Where a phi block (`genlBlock`, `genlBreak`) or an `if` (`genlIf`) converges on
a struct or array of at most `GenlAggCopyMin` bytes, each path stores its value
into an `alloca` made in the entry block (`%merge`) and the join loads it. LLVM
never splits a phi of an aggregate into one per scalar, so a loop carrying one
(an inlined function returning an `{ok, v}` struct or an `Option[i64]`) stayed
scalar, while mem2reg and SROA turn the slot into a phi per scalar. Measured
8 October 2026 on a cursor summing a `&Array[i64]`: the optimized loop was
scalar before and the same vector loop as a counted `while` after. A large
aggregate keeps its phi, because the memory pass below gives that a slot of its
own, and a GPU target keeps it too, where an aggregate is carried as its leaves.
A pointer, including the nullable-pointer `Option[&T]`, is not an aggregate and
keeps its phi.

### Zero-size values

**No load or store of a zero-size value is left in the module.** Expression
generation reads and writes a value of any type alike, so an empty struct (a
fieldless actor's state among them) or `void` gets `load`s and `store`s that
move no bytes. LLVM's address sanitizer checks such an access as touching the
byte at the address and the one before it, and so reports one at either edge of
a heap block. Once the module is generated, after `genlAggCopies` and before it
is verified or dumped, `genlDropZeroAccesses` (`genllvm.c`) deletes each, on
every target, a load's uses taking the zero value. One pass does it, rather
than a test at each place generation emits an access.

### Large aggregates

**A struct, array or tuple of more than `GenlAggCopyMin` (64) bytes is never
carried as one LLVM value.** Expression generation makes every aggregate a
first-class value — a variable read is one `load` of the whole, a literal an
`insertvalue` chain, a copy one `store`, an argument and a result passed
whole — and LLVM's backend takes such a value apart element by element, as
instcombine does a load or store of one up to 1024 elements long: an
`Array[u64, 1024]` is a thousand values for instruction selection to schedule
and allocate, and a copy of an `Array[i8, 100000]` crashed it. So once the
module is generated, before it is verified or dumped (`.preir` shows the
result), `genlAggCopies` (`genlaggcopy.c`) moves each such value into memory,
which is how clang generates C's structs. **Why 64:** measured on seven
structs of N `u64`s and one more, each made by a call and gathered by a
literal, carried whole a value of 24 to 136 bytes cost a debug build's code
generation a few milliseconds and a release build nothing measurable, while
one of 1 KiB cost 0.1 s and one of 8 KiB 5.6 s (debug) or 3.6 s (release); and
at 64 every `geomath` type is still carried whole (a `Mat4` is 64 bytes), so
its bench runs as it did, where at 16 a `Mat4` times a point ran 65% slower
(and a `Mat4` times a `Vec4` four times faster). Measured 4 October 2026.

The rewrite:

- each value gets a **home**, an address holding it. A `load` copies what it
  reads into a slot of its own with `llvm.memcpy`, at the load, so the value
  is what memory held there whatever is stored after; one whose only uses
  read a part, or store or return it once, with nothing between that could
  write memory, is read where it lies instead. An `insertvalue` copies the
  aggregate it adds to, or takes its slot over where it is that value's only
  use in the same block, and stores the part. An `extractvalue` is the
  part's address in its aggregate's home: loaded for a small part, the
  address itself for a large one. A select chooses between two homes, and a
  phi has a slot of its own, copied into at the end of each predecessor (a
  block put on an edge from a block branching elsewhere too);
- a `store` and a `ret` copy from the home; a null constant is a `memset`, a
  struct constant stored field by field, any other array constant copied from
  a private constant of it;
- **a returned value is made in the caller's slot** where its home is a slot
  used in the returning block alone, and only to make it
  (`genlAggReturnsInPlace`, once the function is rewritten): the slot and the
  copy go. A home whose address a call was given, or that another block uses, is
  copied as before, and so is a variable a debugger is told of, which it reads
  from storage of its own. **Why:** a debug build shares no
  slots, so every `return` of a function kept one of the result's size for the
  whole call. Ten early `return Err`s of a 37 KB `Result` held 300 KB, and
  overflowed the 1 MB stack of a Windows program's main thread (29 December
  2026). Nothing can tell: the caller reads its slot only once the function
  returns, and passes one nothing else holds;
- **a function taking one takes a pointer** (`genlAggByPtr`, a smaller one
  too: "Lending a place to a call", below), and **one returning one fills a
  slot its caller passes first** (`sret`), as clang's Win64 convention does
  for C. Each such
  function is remade with that type under its name (its body, attributes,
  COMDAT and debug information moved over), and every call to that type,
  direct or through a vtable slot or a reference, passes homes; every object
  this compiler makes agrees. A **C-named function** keeps the C ABI
  (`genlcabi.c`): `genlCAbiDeclare` marks it `"cone-cabi"`, which the pass
  reads and removes. So does a call made as the C ABI passes values
  (`genlCAbiCall`), which it marks `GenlCAbiCallMark`: through a `&fn @c`
  reference the callee is a loaded pointer, not the marked function, and a C
  shape the pass would otherwise remake (arm64 Apple's `{ float, float, float }`
  result, or its `[4 x double]` argument) would no longer be C's. The pass
  reads the mark at the call and clears every one as it ends.

**A smaller aggregate result is returned in registers or through its caller's
slot, never one register per field** (`genlAggRetClass`). LLVM returns a
first-class aggregate one register per field, and Win64's backend sends the
third and fourth floats of a `Vec4` through the x87 stack, through memory, on
every return. The same remaking, of every function, declaration and call of
that type, direct or through a vtable slot or a `&fn`, returns:

- a struct, array or tuple of **2 to 4 `f32`s, or 2 `f64`s**, with no padding,
  as one vector (`<4 x float>`, `<3 x float>`, `<2 x double>`): one `xmm`
  register. The callee builds the vector from the value's parts, and the
  caller the value from the vector's elements;
- **any other of up to 16 bytes** as one integer of its size rounded up to 1,
  2, 4 or 8 bytes, or `{ i64, i64 }` (two integer registers), through a slot
  of the frame, as clang coerces a C struct: the callee zeroes the slot where
  the value's scalars leave a byte (padding, or bytes past its end), stores
  the value and loads the integers; the caller stores the integers and loads
  the value. **One or two scalars return as they are**, as Rust's `ScalarPair`
  does, since LLVM already gives each its own register: a slice's pointer and
  length, a pair of `i32`s;
- **one of 17 to 64 bytes through a slot its caller passes first** (`sret`),
  the value stored there whole and loaded whole after the call.

The return shape is a function of the LLVM type alone, so every module
computes the same one.
**Measured** against returning every aggregate whole, on `geomath`'s bench
with its matrix methods out of line (each operation a call; i7-13700HX, best
of 15, at the `generic` / `raptorlake` CPU): `Mat4 * Vec4` 6.6 / 3.8 ns
against 11.7 / 6.9, `Mat3 * Mat3` 6.7 / 6.2 against 10.0 / 9.9, `Mat4 * point`
3.2 / 3.3 against 3.6 / 3.5, and `Mat4 * Mat4` 18.6 / 9.4 against 18.3 / 10.9,
every result the same bits. Measured 4 October 2026.

A home is never written once its value exists, which is what lets a part's
address, a select or a callee read it in place. Each copy is made where its
value was loaded, stored, passed or returned, so what each sees of memory,
and the order of every call, a drop among them, is what it was. An
instruction the pass does not know is handed its operand loaded whole from
the home, and stored into a slot when it makes one, as before. A release
build's optimizer then forwards the copies (`memcpyopt`, SROA); a debug build
keeps them. **Not on a GPU target**, where `llvm.memcpy` is not legal Vulkan
SPIR-V and its own pipeline breaks every aggregate into scalars
(`genlGpuAggregates`, section 7).

### Lending a place to a call

**A struct, array or tuple argument of more than 16 bytes, holding more than
two scalars, is passed as a pointer** (`genlAggByPtr`, `GenlPassPtrMin`), and
that pointer is to its caller's own storage, with no copy, wherever the
permissions prove that nothing can change that storage until the call
returns. "By value" stays the language's promise: the callee sees the value
its caller passed, whatever the call does meanwhile. The rule (`genlLendable`,
every case written out, anything not named copied, since a wrong lend is a
miscompile):

- the argument's type is passed as a pointer, nothing finalizes it, and it
  holds no traced reference (a finalizer and a collector's root take its
  slot's address);
- it is a variable, or a field, tuple element or array element of one at any
  depth, **never reached through a reference or a pointer**. A `mut` slice's
  element may be written through another alias, and what an `imm` reference
  reaches may be freed by a later argument: in `take(*r, consume(own))`,
  with `r` borrowed from the `Rc` `own`, the borrow's last use is before
  `consume`, which may free what `r` points at, and flow lets it;
- the variable is a local or a parameter: never a global or a static, never
  a match's binding sharing another variable's storage (`flowMatchInPlace`);
- flow saw its whole function, and nothing there borrows it, or a part of it,
  with a permission that may write (anything but `imm` and `ro`, `opaq`
  included, since an atomic is written through one), nor makes a raw pointer
  of a borrow of it (`VarLendWritable`, set by `flowLendNote` as `borrowFlow`
  walks each borrow). So no `&mut` route to it is passed in the call or held
  anywhere: `viaMut(u, &mut u)` copies `u`;
- a `let` variable is then lent. One the program may assign is lent only
  when no other argument, nor the callee's expression, holds anything that
  could assign it (`genlLendQuiet`: names, literals, reads, borrows, casts,
  calls, and literals of them; an assignment, a swap, a block or an `if` is
  not), since those may run after its load: `take(z, (z = w).b)` copies `z`.
  A call cannot reach it, since nothing borrows it to write.

Only a call keeping Cone's convention lends (`genlCallLends`): a direct call
of a Cone function, or one through a `&fn`, a pointer or a vtable, which
every module remakes alike. Not a C-named function, which keeps C's ABI
(`genlcabi.c`); not an `inline` function or an intrinsic, which have no call;
not a construction by a declared `init` (`genlNewArgs`), whose arguments are
copied; not in a split method, whose arguments may wait in flight across a
seam (`genlExprsAcross`); not on a GPU target, where nothing is passed as a
pointer and every function is inlined.

**Generation hands the pass a place.** `genlFnCall` evaluates each lendable
argument as its place's address (`genlAddr`) and a load from it, marked
`GenlLendMark` (`genlArgsLending`), every other argument as its value. In
`genlAggCopies`, a marked load whose every use is an argument a Cone function
takes as a pointer (`genlAggLent`) is passed its address, and the load goes.
Anything else passed as a pointer is copied into a slot of the caller's
frame (`genlAggArgPtr`): a value loaded for that call alone by
`llvm.memcpy` where it was loaded, so it is what memory held there, copied
wide; another call's result of 17 to 64 bytes is passed the slot it was
returned in, which only that call writes; any other value is stored, one of
floats alone 16 bytes at a time, as vectors (`genlAggWideStore`), so the
callee's 16-byte loads are forwarded from stores of the same bytes. A large
value's home is its place where it is lent, and is passed as before
otherwise.

**The callee reads its caller's storage where it is**, unless it may change
it. Its parameter is `ptr noalias readonly captures(none) dereferenceable(N)`:
nothing changes what it points at until the call returns, and nothing keeps
it past. `genlParmVar` stores each parameter into its variable's slot, as
always, and marks the store `GenlParmHomeMark` where the parameter is only
read (`genlParmInPlace`: its binding is not `var`, flow saw no borrow of it
at all, nothing finalizes its type, it holds no traced reference, and the
function is neither split nor C-named); the pass then makes the pointer the
variable's slot (`genlAggParmInPlace`), and every read, and every lend of it
on, is through the pointer. In a `--debug` build the variable's slot is kept
as a pointer slot holding that incoming pointer (marked `cone.parmslot`; the
pass stores the pointer into it), and the debug declare names the slot with
`DW_OP_deref`, so a debugger reads the value anywhere in the function, past a
call, where the incoming register is gone (row 867; CodeView's
`S_DEFRANGE_REGISTER_REL_INDIR`). Release builds keep no slot. Any other parameter is copied into its slot as
the body begins: a large one by `llvm.memcpy` from its home, a smaller one
loaded whole (`genlAggParmLoad`) and stored. A borrow of a parameter takes
the address of that copy, so the pointer is never kept.

**Why 16 bytes.** Passed whole, a 16-byte `Vec4` is four floats in registers
or stack slots. Passed as a pointer, a `Vec4` made in registers must be
stored first: measured on out-of-line functions of a 12-byte `Vec3` and a
16-byte `Vec4` made fresh in each call, a pointer for every struct of three
scalars or more was 2.1 to 2.7 times slower on `Vec3` (`cross` then `add`,
4.9 → 10.4 / 13.2 ns) and 1.3 times slower on a `Vec4` dot product (1.09 →
1.38 ns), while it gained on `Mat4 * Vec4` (1.39 → 1.08 ns) and a `Vec4`
chain whose accumulator it lent. At more than 16 bytes the pointer gained
everywhere measured.

**Measured** on `geomath`'s bench with its matrix methods out of line (each
operation a call; i7-13700HX, best of 9, interleaved, at the `generic` /
`raptorlake` CPU), against passing every argument of 64 bytes or less whole:
`Mat4 * Mat4` 6.9 / 5.9 ns against 18.8 / 8.9, `Mat4 * Vec4` 1.40 / 1.08
against 6.8 / 3.9, `Mat4 * point` 1.66 / 1.50 against 3.2 / 3.4, and
`Mat3 * Mat3` 4.4 / 4.2 against 6.8 / 6.2, every result the same bits; the
shipped bench, its methods `inline`, is unchanged. The matrix, a `let`
local, is lent; the bench's other operand, a `mut` slice's element, is
copied, and a release build's optimizer forwards that copy itself where it
proves nothing the call reaches can write the slice's memory. Measured 4
October 2026.

### noalias on a borrowed parameter

LLVM keeps a borrowed value in registers across a loop only when it knows no
other pointer reaches that memory, and the permissions already say so.
`genlBorrowAttrs` (called where `genlGloFnName` makes the symbol) marks a
parameter that is a borrowed reference, thin or a slice, in a region that is not
a `RegionRef`:

- `&uni T`: `noalias nonnull`. No other live reference reaches it.
- `&imm T`, where `T` holds no atomic inline (`itypeHoldsAtomic`) and the
  permission is not a lock's: `noalias nonnull readonly`. An atomic is written
  through an immutable borrow by design, as Rust's `UnsafeCell` is.
- `align <ABI alignment of T, capped at 16>` beside it: LLVM may hoist a load past a
  conditional exit only if it is safe to speculate, which needs the alignment as
  well as the size (a matmul over `&imm, &imm, &uni List`, 2.8 s without, 0.87 s
  with). 16 is what the heap gives (core's `RawBlocks`). The attribute assumes a
  borrow's address meets the pointee's alignment up to 16, as a read through that
  borrow already assumes its ABI alignment. A cast from a pointer or integer to a
  reference is not checked for it (`castRefPermCheck`, `castRefRegionCheck`); whether that changes
  belongs to `trust` (`WI\trust.md` in the MyDrive Cone domain).
- `dereferenceable(<store size of T>)` on both, added by `genlBorrowDeref` as
  the body is generated, because a pointee's layout is not known when the
  signature is (the pointee of a reference is generated later,
  `genlPointeeLater`); a declaration has none.

**A slice** (`&uni Array[T]`, `&imm Array[T]`, a `&str`) is one `{ ptr, i64 }`
value, and no attribute can sit on a struct. So `genlAggCopies` passes every
parameter of that literal struct type, in a function with Cone's convention and
in each call to a function type taking one (through a function reference or a
virtual reference as through a name), as two scalars, the pointer then the count
(`genlAggIsSlice`; the body joins them again with `insertvalue` as it begins,
`genlAggParmJoin`, which LLVM's own passes undo). A `&uni` slice's parameter
is marked with the string attribute `cone-slice-borrow`, which
`genlAggSigAttrs` turns into `noalias` on the pointer at its new position. The
pointer gets neither `nonnull`, since an empty slice's may be null, nor
`dereferenceable`, since the count is not in the signature. An `&imm` slice and
a `&str` get nothing: `noalias readonly` on them slowed one benchmark (fasta) by
6% and no measured program gains from it. A slice returned stays one value.

`&mut` (shared mutable) and `&` (read-only, maybe changed by others) get
nothing, nor does a pointer, an owning or virtual reference, a
lock's guard, a C-named function (`genlIsCAbiFn`: its caller is C), a split
method (its first half hands its parameters on to the halves after it), a GPU
module, or a function this does not name: an async half, a `parallel` body
and a vtable thunk are made elsewhere and carry none. A method's `self` counts
as any parameter. `genlAggSigAttrs` copies a pointer parameter's attributes
across when it rewrites a signature, so they survive "Large aggregates".

**The `self` of a `final` or of a drop gets no `noalias`** (`genlRunsDeaths`:
a type's `final`, an enum's copy kept in a variant, and the compiler-made
`-drop`; `nonnull`, `dereferenceable` and `align` stay). The deaths of what the
value holds run inside them, and a value's `final` may reach its container again
by a raw pointer made a reference, or by a shared reference (a `Gc` cycle does it
in safe code), so the promise "no other live reference reaches it" is false
there: with it, LLVM keeps a pool's counters in registers across the finalizers
and loses what they add (`packages/pools/tests/reentry.cone`, release). The
checker's rules inside `final` are those of any `&uni`. A `&uni` method other
than these that runs a value's `final` in the middle of its own work still
carries `noalias`. `DensePool.clear` was one; it takes `&mut` now.

Everything this relies on is the checker's: a `&uni` lent beside a borrow of
one of its parts, or a `&uni` or `&imm` of a global, is refused (cases
`ref_noalias_reject`), so a `noalias` cannot meet an alias. If a miscompile
ever points here, build the program with `--no-noalias` (or `CONE_NO_NOALIAS`
set in the environment, which reaches every `conec` a build tool starts) and
compare.

### noalias on an allocation's return

`fn @noalias` (`DclNoAlias`, an attribute beside `@c` and `@initpure`) says the pointer the
function returns is a fresh block, one no other live pointer reaches. A function with a symbol
(`cone_rawBlockAlloc`, `Rcw.alloc`) gets `noalias` on its return in `genlGloFnName`, so every
direct call sees it. An inline one (`RawBlocks.alloc`; `Uni`, `Rc` and `Arc`'s `alloc`; and
`MemRegion.allocate`, which calls the region's function through a pointer) has no symbol: the
attribute goes on the call that gives the inlined value (`genlFnCallInternal`), where that value
is a call. Where it cannot be kept it is refused, `ErrorNoAliasAttr` (1623), never ignored: a function
whose LLVM return is not a pointer, or an inline one whose value is not a call. The spelling is
PROVISIONAL (Jon approved it "for now", 9 Nov). `--no-noalias` and the GPU leave it off. The region contract in core (above
`MemRegion`) is what a user-written region must satisfy. Arenas, pools and `Arena.alloc` are not
marked.

### A split method

An actor's behaviour holding an `await` is cut at each one, a seam, where it
returns to the dispatcher to wait ([Flow](flow.md), "A seam", which says what
each variable in scope does there and which behaviours are split). A seam is a
return to the dispatcher, not to the author: what the author can see -- when
each value dies, and in which order -- is what the method does uncut. So a
split method (`awaitSplitOf`, `GenState.seams`) is generated whole, more than
once (`genlawait.c`):

- **Its first half** is the method itself (`genlFn`). Each seam (`genlAwait`)
  evaluates what is awaited, then in the seam's order: every lock whose
  borrow ends there is given back (`genlSeamGiveBack`) -- a local guard's
  (flow marks it `VarSeamHeld`, and generation gives it a flag as a drop flag
  is given) and a temporary guard's (`GenTemp.held`); the record is built, each
  value **moved** into it by a load of its slot (`genlSeamRecord`), with no
  count adjusted; nothing droppable is left, so nothing more is dropped; the
  record is parked ("A message's reply", below); and the function returns,
  with no value. What follows the seam is generated into a block of its own,
  `resume`, which no path reaches in this half -- but at a seam awaiting a
  future, where the path finding the future's value there already goes on
  into it ("A message's reply", "A future").
- **Each seam's second half**, `<method>'<n>` (`genlSplitHalf`), is the method
  generated again as a function of its own: its entry stores 'self', moves the
  record's values back into the slots they came from (`genlSeamEntry`), sets
  the drop flag of each variable in scope at the seam that the record does not
  carry, and a given-back guard's, to say it holds nothing, and branches to the
  seam's `resume` block, where the value awaited is its result parameter. The
  method's body before the seam is generated too, in a block no path reaches
  but a loop's back edge. Every scope's end after the seam, every `return`, and
  each statement's temporaries' end are the method's own, so each value dies
  where, and in the order, it would uncut.

Every half generates every seam, so a seam in a loop, or a later one, ends the
second half too, building its record again. The record is laid out by the
first half to generate the seam (`genlSeamLayout`, `AwaitNode.genseam`) and
checked in every later one: its fields, in the order the values would die,
are the values **in flight** across it, the newest first; the temporaries
waiting for their statement's end (`GenTemp`), the newest first, but a lock's
guard and any that does nothing as it dies; and flow's record of variables
(`seamvars`: holding its value, and used after the seam or droppable), the
last declared first, but `self`, which the dispatcher lends each half afresh,
each bringing its drop flag where it has one. **A match's binding by value
(`flowMatchInPlace`) is no variable of its own to the record**: it names the
matched value's storage, which its owner (`flowDropOwner`) carries once -- by
the owner's own entry where that is carried, else, if the binding is used after
the seam and the owner holds a value but would not be carried, by the owner in
the binding's place. An owner that holds nothing at the seam (the binding took
the whole payload, `case let Ok(x)`) leaves the record nothing, so the
abandoned record's drop function (`genlSeamDrop`) and trace function
(`genlSeamTrace`), which walk the same fields, see the value once, in `x`.
A value in flight is one
generated before a later operand holding a seam -- `x` in `two(x, await
give())`, a call's argument or receiver, a literal's field or element -- which
belongs to no variable: `genlExprsAcross` keeps it in a slot of its own
(`GenFlight`, rooted as a local is) and reads it back once the last such operand
is made, so that slot is what the record carries. A struct or tuple literal
makes all its values before it builds the aggregate, so none of it is in flight
part built.

A second half's parameters are `self`, the record (one struct, named
`<method>'<n>.record`, by value), and the value awaited. **An empty record is
no parameter**, and a void `await` (under `--await-direct`, below) gives no
result. A second half returns what the method returns. A seam awaiting a
behaviour waits for its reply (next). Under `--await-direct` (`awaitDirect`),
which is for tests, a seam awaiting anything else hands its record straight to
its second half, with the value awaited, and returns what the second half
returns. `concurrency_await_split` runs each split behaviour beside its twin
with no `await` and pins the halves' shapes.

**Where a seam cuts inside a statement**, the rest of the statement runs after
it, so an address is never held across it: a place written to the left of the
`await` -- a plain path ([Flow](flow.md), "A seam") -- is reached again after
the seam. `genlExprsAcross` takes its operands in `awaitOrder`'s order, a
receiver or a borrow of a plain path written before the last operand holding a
seam made just after it, never in flight; an index holding a seam is made
before the place it indexes (`genlAddr`, its values handed to
`genlArrayIndex`); a swap's side holding a seam reaches its place before the
other side does; and an assignment's value, made first, is kept in flight
(`genlKeepAcross`, `genlKeptAcross`) while a place holding a seam is reached,
then stored (`genlStoreTo`). A place indexed through more than one seam, both
places of a swap, a slice's bounds and a parallel assignment's places make
their indexes first (`genlPlacePre`): the arguments of every index in the
chain, from the innermost holding a seam outward (`awaitChainLevels`), and of
a swap's two sides or a parallel assignment's places in turn, are one operand
list for `genlExprsAcross`, so each value made before a later seam is in flight
across it; the values are noted for the indexes (`GenPre`, `genlPreOf`) until
the places are reached, and `genlAddr` and `genlSubslice` take an index's
values from there rather than making them, the arrays and slices reached after
the last seam. An `await` whose construct still holds an address or memory
being filled across it -- an index whose place's base is an expression holding
a seam, an array's contents filled in memory -- is not split
([Flow](flow.md), "A seam").

### A message's reply

What a seam awaits is a behaviour of an actor, one that returns a value (one
returning nothing sends no reply, and type check refuses an `await` on it),
sent awaited: type check made
the call the handle's second method for it, whose last argument is the
request's envelope (`AwaitReplyNode`). The envelope is in the message, never
in the method's parameters; what the author wrote is unchanged. The seam's
record waits in the awaiting actor's **pending table**, `Pending`, a hidden
field of its state, and the reply, a slot in the awaiting actor's mailbox ring,
is resumed by the actors package, which calls the second half.

- **The envelope** (`genlAwaitReply`) is generated where it is passed, before
  the seam, since the request carries the record's id. So the seam is laid out
  there: what is in flight across it is what was in flight as its `await`
  began (`GenState.awaitflights`), and its temporaries are all made by then;
  `genlAwait` checks both again at the seam. A record that is not empty is
  given a slot in the table (the actors package's `parkReserve`, with the
  record's size, its **drop function** and its **trace function**, below), which allocates its block:
  the slot's index is the record's **id**, a plain index (`parkReserve` returns it, and the generated code passes
  it to `unpark` and `parked` as it is). The reply's id word, made by `replyFor`, adds the generation the
  program's end had reached, which the actors package strips before it calls the resume function (it drops an
  answer to a record the end has taken).
  The actor's generated
  `<Actor>.replyid'` (or `<Actor>.reply'`, where the record is empty) makes the
  envelope, an `actors.Reply` (one call of `actors.replyFor`): it takes one
  count of the awaiting actor, so that it cannot die while the reply is owed,
  and holds the seam's **resume function** (the tag), the id, and the size of
  the value awaited. It allocates nothing.
- **The seam** moves its record into the slot's block (`parked`) and returns.
  The reply cannot be resumed before then: it comes to this actor's
  mailbox, which runs one message at a time.
- **The answer.** The actor answering claims a slot in the awaiting actor's
  mailbox ring and writes the resume function, the id and the value into it
  (the value in a box of its own where it is too large for the slot's payload),
  then publishes it (`actors.answerNow`, `answerAt`, `answered`), knowing
  nothing of the awaiting actor's type. `answerTo` claims the slot before the
  value is written, so the compiled code writes into it. The count the
  envelope held becomes the scheduler's owner when the publication finds the
  actor idle, as a send's would.
- **The resume function**, `<method>'<n>.resume(state, [id,] data)`
  (`genlSeamResume`), is what the actors package calls when its worker reaches
  the reply's slot (`actors.resume`, `resumeId`): it takes the record out of the table at id,
  frees its block, and calls the second half with the record and the value,
  both moved. **An empty record has no slot, no id and no lookup**: its
  envelope and resume function take none.

A behaviour that returns a value and holds an `await` answers its own request
whichever half returns its value. The request's envelope waits, while the
behaviour runs, in the state's hidden `Answer` slot, which the dispatcher fills
(`actors.ask`, or `askNone` for a send with no `await`, whose value is then
dropped). Each seam of such a method takes it into its record first
(`GenSeamAnswer`), leaving the slot empty, and the second half's entry puts it
back. So the dispatcher answers only when the slot still holds it, the first
half having returned a value rather than parking (`answerAt` takes the call's
value by value and moves it into the reply; a parked method's value is
undefined, so `answerAt` forgets it, `mem.forget`).
The resume function answers likewise once the second half returns
(`answerTo`), dropping the value where nothing awaits it.

**An operation's reply.** What a seam awaits may instead be an operation: a
value of an instance of the actors package's `Awaitable[R]` (type check set
`AwaitNode.awaitable`; the aio package's I/O operations are such values), whose
answer is an `R`. It comes back as a behaviour's value does, in a reply, so
everything above holds but the request. The seam is laid out once the operand
is made, as a seam with no envelope argument is; its envelope is made there by
the same functions (`genlSeamReply`); and the Awaitable, moved into a slot of
its own, is handed with the envelope to the actors package's `startAwait`,
which calls the start function its maker stored in it (a closure, or a context
word and a function, `Awaitable.of`). Nothing of the Awaitable
is finalized: its maker's context is the start function's from then on. The
maker writes the answer into the envelope as `answerNow` does, from whatever
thread finishes the operation, or lends it (`answerLent`: the answer stays in
a place of the maker's own until the dispatch has moved it to the worker's
stack, just before the resume function is called, which takes it from there as
from a box), and the reply's dispatch calls the resume function. The 'await'
adds nothing to the `R`.

**A future.** What a seam awaits may instead be a future: a value of an
instance of the actors package's `Future[T]` (type check set
`AwaitNode.future`), the consumer's reference to a future that a call of a
behaviour returning a `T` made where its value is kept (`actorFutureCall`
made the call the handle's method that makes the future and sends the request
awaited, its envelope the future's producer's reference). `genlAwaitFuture`
generates the seam. Every borrow ends and every lock is given back first,
whichever way the behaviour goes on; the future is moved into a slot of its
own, and `actors.futureReady` asks whether it has its ending already. If it
has, the behaviour goes on **where it stands**: no record, no envelope, no
return to the dispatcher, the code after the seam reached from here. If not,
the envelope is made as for a message, and handed to
`actors.futureRegister` with the future, which allocates a waiter (the
future's reference, a link, the actor awaiting and its resume function and
id) and puts it on the future's waiter list with one compare-and-swap, or
finds the list closed because the future has its ending by now. Parked, the
record moves into its slot and the method returns, as at any seam; the future
publishes a reply slot in the awaiting actor's mailbox when its value arrives,
carrying the reference, and the resume function opens it. Abandoned instead,
the future drops the waiter, as an envelope dropped unanswered is, so the record
stays parked until its actor's death drops it ("An abandoned record"). Not parked, the slot
reserved for the record is given back, its block freed with nothing in it,
and the behaviour goes on where it stands, as above. **Opening the future**
(`genlFutureOpen`), on either path, asks `actors.futureOpen` where its value
is -- a panic, at the `await`'s line, if it never arrived -- reads the value
out, marks a move value taken (`actors.futureTaken`) so that the future does
not finalize it again, or counts a copied one again (`genlAliasHeld`), and
lets go of the future's reference the `await` took. The value waits in a slot
of its own (`GenState.resumeslot`), which the opened value fills on the
arrived path and the second half's entry fills from its parameter.

**An abandoned record.** A record parked in the pending table has a drop
function, `<method>'<n>.drop(record)` (`genlSeamDrop`), declared where the seam
is laid out and handed to `parkReserve`: each of the record's values that does
something as it dies is finalized, in the record's order -- the order the
values would die in -- a variable carried with its drop flag only where the
flag says it holds its whole value. A hollow one, part moved out, is released as
its scope's end releases it (`genlHollowReleaseRef`; flow's `SeamHollow` note on the
seam's variable, read from the flag where there is one): what moved, by the
moves that reach this seam (`AwaitNode.hollowed`), is left, the allocation is
freed.
The table calls it when its actor dies with the record still parked
(`Pending`'s finalizer), which happens only when the envelope the record was
owed was dropped unanswered: the I/O it awaited was ended at the program's end,
or the actor that was to answer abandoned its own continuation, which held the
envelope, or the future the record waits on was abandoned so, dropping the
envelope parked on it ("A future"). The second half never runs. An empty record parks nothing and has no
drop function.

**A traced record.** A record that holds a traced reference (a reference into
an actor's own region) has a third function, `<method>'<n>.trace(record, mode)`
(`genlSeamTrace`), handed to `parkReserve` beside the drop: each field whose type
holds one is walked with `genlTraceAt` (a variable carried with its drop flag only
where the flag says it holds its whole value), so each such reference is handed
to its region's `mark` with the slot it lies in the record. The table keeps it
in a core `TypeRecord` made in the record's block, with an `Erased` value naming
the record, and `Pending` declares `GcTraceElements` giving those, so the state's
own trace reaches the parked records and the actor's collector moves what they
hold. A record holding none passes a null trace. (The collector package's `Gc` is
refused in an actor, so no other region's reference is parked.)

### A parallel each

A `parallel each` ([Block](../nodes/block.md), "Type check") stays one loop in
the IR, which flow checks as it checks any loop, and is generated in two places
(`genlpar.c`). Its outer block is `FlagParallel`; `genlBlock` generates the
statements before the index `k'` where they stand (the source made ready, the
range `lo'` and `hi'`), and at `k'` calls `genlParallelRun`, which generates `k'`
and the loop into **a function of its own**, `<fn>.parallel(record *u8, lo
usize, hi usize)`, internal and with a debug subprogram in a debug build, and
puts a call of the actors package's `parallelEach` over `[lo', hi')` in their
place. The function is generated in the middle of its caller as `genlFn` is (the
caller's builder, alloca point, roots, temporaries and block stack are set aside
and restored), with `lo'` and `hi'` redirected to allocas of the piece's own
holding the parameters, so the loop counts the piece's range.

**What the loop uses from outside is found as it is generated, not before.**
No closure exists, and a pass is run by whichever worker takes it, so the piece
cannot use the caller's frame directly. `genlVarSym`, where every use of a
local reaches its slot, asks `genlParCapture` while a piece is being generated
(`GenState.parbody`): a variable whose slot is an instruction of another
function (`LLVMGetBasicBlockParent` differs from `gen->fn`) is *captured*: its
address is taken from the record at the function's entry, ahead of the allocas
(element `i` of the record, an array of pointers), and stands for the variable
from then on (`var->llvmvar` redirected). The first use fixes the variable's
place in the record. A small variable (128 bytes or less) is also copied into a
local of the piece at that point and the copy stands for it (`genlParInvariant`):
the piece's stores into the items it changes may, as far as LLVM can tell, land in
the caller's variable, so read in place its fields (a source's position and length,
a list's pointer and count) are loaded again on every pass, while from a local they
are held in registers and the bounds checks fold into the loop count. The copy
is by an allow-list (`genlParPlain`): numbers, data-less enums, borrowed references
and raw pointers (the pointer value only), and tuples, arrays and structs made only
of those, a List's header among them. Anything else is read in place: an atomic, a
lock, an owning reference (`Uni`, `Rc`), a virtual reference, an arena, a type
parameter; so is a builder's bag (`parBagName`, a plain `usize` the lowering writes
from the passes). The copy is a bitwise read into a local that is never finalized.
After the piece, each captured variable's slot is put
back, and the caller makes the record, an `alloca` of `[n x ptr]` holding the
slot of each, and passes it. So a variable is read in place, where it lives in
the caller's frame, for as long as the loop runs: that is why an outside
variable is read-only in a body (pareach.c checks it), and why the loop's end is a
join. A loop inside a piece's body is a piece of a piece: its captures are
taken from the outer piece's record in turn (the record is made inside the outer
piece, and `genlParCapture` captures there what the inner found), and the inner
loop is a different `parbody` with its own list.

**A number range's count is worked out here**: `genlParCount` widens the two
bounds to usize (sign-extending a signed type), takes their difference
(wrapping, which is exact as an unsigned count whatever the signs), adds one for
`<=`, and is zero where the last is below the first; the pass variable is the
first bound plus `T.from(k')`, wrapping, which cannot pass the last bound.

A parallel builder ([Block](../nodes/block.md), "Type check") needs nothing more of
generation: its piece's list is a local declared after `k'`, so it is generated
in the function with the loop, and the bag before `k'` and the join after the
loop are the caller's.

**In an actor's behaviour the loop is a seam.** Type check follows the loop with
an `AwaitNode` whose `par` is set (`awaitParNew`), so flow, `awaitSplitOrReport`
and `genlSplitHalves` treat it as they do an `await` that parks (`awaitParks`):
the actor's pending table, the seam's record, `.resume` and `.drop` functions. A
split method's second halves each generate the piece again (its name made
unique), which is harmless: only the first half's call is reached. At the end of
`genlParallelRun`, finding the `par` seam among the block's statements
(`GenParSeam`, `AwaitNode.genpar`), no call is made. The captured variables'
values are copied into a block of the runtime's (`parBlock`: `[n x ptr]` of
pointers, then a copy of each), the record points into the copies, and
`genlAwait` (`node->par`) hands the range, the piece, the block and the seam's
resume function to `parSeam` after parking the record in the pending table as an
`await` on a future does (`parkReserve`, `parked`). The behaviour then returns to
the dispatcher. The copies are bitwise and never finalized: the originals are in
the record, nothing writes the variables, and the second half moves them back
afterwards. A copy of a borrow would point into a frame that is gone, so type
check refuses a borrow held in a variable the body reads and a source array in
the frame (`ErrorParFrame`); `self` is the one borrow a piece reads, and what it
points at is the actor. The runtime side is the actors package's parallel.cone,
"A PARALLEL EACH IN A BEHAVIOUR". In any other actor method (a synchronous
`fn`, `init`, `final`) there is nothing to cut, and the loop is the blocking call.

`genlFn` clears `parbody` for the functions it generates in the middle of a
piece (a drop a death asks for).

### A generator

A generator ([Parse](parse.md), "It generates a generator's declarations") is a
struct holding its parameters as fields, and a method `next` whose body is the
author's (`genlyield.c`). Its seams are `await`'s, cut differently: `next` is
generated **whole, once**, entered through a switch on the struct's state field
(`GenInfo.state`) which `genlGenBegin` builds at the function's entry:

- state 0, the default: the body from its start, the generator just made;
- state *k*: just after the *k*-th `yield` in the order written
  (`YieldNode.yieldno`, numbered once the function is walked);
- `GenDone`: the body has ended, and `next` hands back None (`walk.none`)
  and runs nothing.

A `yield` (`genlYield`) makes the result `next` gives, ends its statement's
temporaries, stores its number in the state and returns the result. What follows
it is generated into a block of its own, which no path in this call reaches; its
seam adds a case to the entry switch, whose block (a stub) stores
`DropFlagEmpty` into the flag of every local in scope that the frame does not
keep, and goes to it. Every `return`, and the body's end, store `GenDone` first
(`genlGenReturn`, from `genlReturn`). Nothing is moved into a record: the
variables that must live across a seam are not in the function's frame of
allocas, but in the generator's.

**The frame** is hidden storage after the struct's fields, one more element of
its LLVM type (`genlGenFrameType`, from `genlStructFields`), so that every
generator of the kind is as large as its parameters and its frame. It holds each
local the loan walk noted, at any seam, as holding its value and either used
after the seam or finalized as it dies (`SeamLive`, `SeamDies`; `genlGenPlan`,
once for all seams), with its drop flag where it has one. A frame local is
generated where it is declared (`genlLocalVar`) but takes its storage, found by
a `getelementptr` of the frame at the function's entry (so that it dominates every
path that resumes the body), instead of an `alloca` (`genlGenFrameVar`), and a
drop flag in the frame is stored as any is (`genlDropFlagBegin`). A match
binding in the matched variable's storage (`flowMatchInPlace`) takes none of its
own, and the matched variable is kept in its place. The frame is not zeroed or
filled by the construction (the struct literal leaves it undefined); nothing in it
is read before the body's declaration made it.

**A two-way generator** (`yields fn(x: T) Y`, `GenInfo.twoway`) has the input as
`next`'s second parameter. The parser wrote the body's local `x`, filled from it at
the start and again after each `yield`, so generation needs one thing more: a call on
a finished generator runs no body, and the done block finalizes the parameter.

**An async generator** (`async fn ... yields`, `GenInfo.isasync`) has a hidden last
parameter of `next`, which only an `await` fills. No source writes it: name
resolution appends it, a `*u8` under a name no source spells, to the `next` of the
`actors` traits `AsyncIterator` and `AsyncTwoWayGenerator` and of every type or
trait whose `is` list leads to one (`StructNode.stepnext`), a generator's struct
and a `yields` closure's among them (`actorStepParmAdd`), and of an instance that
satisfies a conditional `is` that does (`cloneStructNode`), so that
every implementer has the same signature and a call of any is a step
(`awaitIsStepCall`). A hand-written one ignores it and never waits. Its `await`s
are seams of the same state machine as its `yield`s: they share the state numbers,
the frame's plan and the drop switch (`yieldSeamVars`, `yieldSeamNo`). The wake is a
struct only generation knows (`genlawait.c`, `genlWakeType`): the walker's actor
state, pending table, resume function, envelope maker (the actor's `replyid'`),
record size, drop and trace, and for the answer the slot's id, the reply's data and
a "waiting" flag. At an `await` in the body (`genlGenAwait`) the generator reserves
the walker's slot and makes the envelope from the wake, sets "waiting", stores its
state and returns `None`, which nobody reads; taken again, it loads the value from
the reply's data. A future that has its ending is opened with no wait.

`await g.next()` (`genlStepAwait`) is a loop on the walker's side: call the step,
and where the wake says waiting, park the behaviour's record, with the generator in
it (a generator body that steps another is left at its seam instead, handing on its
own wake). The seam's second half, handed the reply's data, takes the step again
from the receiver, passing zeros for a two-way step's input, which a body that is
mid-way does not read, and parks again at the same seam as often as the body waits.

**A generator that would hold itself** -- a local whose type is the generator's own
kind, as the sub-generator of `yield each walk(t.left)` is in `walk`, or one that
holds it in its frame -- has that local's storage on the heap (`GenFrameBoxed`,
`genlGenSelfHolding`): the frame holds its address, made by `malloc` at the first
call (state 0) before the switch, loaded at the entry as the local's storage, and
freed when the generator dies. Mutual recursion boxes the local that closes the
cycle. A generator that holds another of a different kind holds it inline.

**Dying** is the generator's `final`, an empty method the parser wrote, whose body
`genlGenBegin` begins with `genlGenDrop`: a generator not yet run holds nothing in
its frame, a finished one has finalized its locals as their scopes ended, and one
left at a seam finalizes what the frame holds there (the seam's `SeamOpen` and
`SeamDies` notes), newest first, a local with a drop flag only if the flag says it
holds its whole value, and a sole owner hollowed by that seam (`SeamHollow`)
released without what moved, by `genlHollowReleaseRef` over the moves flow listed
on the seam (`genlSeamMoves`), as `genlSeamDrop` does for a record; then the boxes
are freed. The parameters, fields of the struct, die after,
with the struct's own drop. The deepest sub-generator therefore finalizes first.

A generic generator's struct is cloned for each use, and each clone is a generator
of its own (`yieldGenCloned`): its own `GenInfo`, so its own plan of the frame,
seams and boxes. A recursive one is boxed in each instance, the sub-generator's
type being the instance itself.

**A generic type instance's method, and a type's copy of a trait's default, is generated
only if something referred to it**
([generic](../nodes/generic.md), "Method bodies on demand"). `genlMemberUnchecked`
skips an unmade one both where symbols are declared and where bodies are generated;
`genlGloFnName`, an inline expansion and a vtable slot stop with a compiler defect
on one (`genlUnmadeDefect`), since generation cannot check a body.

**A generator's struct belongs to every object that uses it**, as a generic's
instance does (`dclIsInstance`): its members are defined in the object of the
package that declares the generator and again in each importer's, from the text
of the declaration the include file carries, shared in a described build
(`GenlShared`) and never exported. The importer's module is not one it generates,
so `genlImportedInstances` generates the struct's methods, `next` and the rest,
as it does a generic's instances. The function that makes the generator is the
package's, exported as any `pub` function is; the importer calls it, and the
layouts agree because both objects made the frame from the same text.

Not tried: a GPU or WebAssembly target (a box is a C `malloc`).

## 7. Output, and what does not work

`--check` reports what a compile would and writes nothing (`congo check` runs it on the package's own
sources). It runs analysis, then generates the module in memory and verifies it (so `--verify` is on), and
stops: before the optimiser and the emit on a native or WebAssembly target, where neither reports a user's
error. A GPU target also runs its own pipeline and kernel checks (`genlGpuEntries`, `genlGpuAtomics`),
since those refuse a kernel's slice or atomic, and stops before the emit. A library's include file is
generated and self-checked but not written, and `ErrorIncWrite` still fires. Linking, which `conec` does not do,
is not covered. Code that gains an error report after `genpgm`'s verify must also run under `--check`.

`--llvmir` writes **two** files: `.preir` before the pass manager and `.ir`
after. `--ir` is not an LLVM option at all — it dumps the Cone IR/AST.
`--asm` adds a `.wat`, `.spvasm` or `.asm`. `--verify` runs `LLVMVerifyModule` and is off
by default (the test suite passes it); one of its rules, a block's one terminator,
is checked on every compile (section 6). `--debug` drops optimization; release is the default.
Debug info is a separate switch, `opt->debuginfo` (`genSetup`): a native build emits it, release
or debug, so a profiler can name a release program's functions, and `--strip` emits none. A
WebAssembly or SPIR-V build emits it for `--debug` alone: a release module is as small as it
can be, with no PDB to hold the information apart. On a Windows triple the module carries the
`CodeView` flag, so the object holds CodeView and the linker (`/DEBUG`, which Congo passes on a
link that is not `--strip`ped) writes a PDB; on Linux the object holds DWARF, which stays in the ELF. The
information does not change the code: a release program's `.text` is the same instructions
with and without it (measured on `nbody` and `richards`; only the displacements into `.rdata`
move, as the PDB's path is written there).
Debug info covers files,
subprograms, each instruction's line and column, and, in a `--debug` build alone, the
parameters and locals of a type it can describe exactly (the paragraph below). A subprogram is in the file its
function was written in (`genlDiFile`: the lexer's url, one `DIFile` for each, the
compile's main file for a node with no lexer), so a sibling file of a folder module,
a submodule and an imported package that is compiled in each have their own.
A subprogram is attached only to a
function this object defines: an imported module's function has a body in the
IR but is a declaration here, and the verifier rejects a declaration carrying
one. Every `genlExpr` sets the builder's debug location to its node's line and
column, and `genlAlloca` puts it back after taking an alloca in the entry
block: positioning the builder before the `allocaPoint` takes that
instruction's location, which is none, and the verifier refuses a call with no
location in a function with debug info. `genlTerm` places each term in `gen->fn`'s
subprogram, and a location whose scope is null is invalid, so every function the compiler
builds itself has a subprogram when debug info is on: the program's entry `main` (genlEntry;
a release build inlines the program's own `main` into it, and an entry with no subprogram
would drop the inlined code's lines), a type's drop, a parallel `each`'s body, a split
method, a kernel, and a counted reference's `cone.dropslow.N` (release only). A new
generated function needs the same.

A function is described by its name alone, with no linkage name (gdb shows the linkage name instead
of the name when there is one, so `break run` found nothing); a closure's function is named `closure`;
a match binding on the matched value's slot (`flowMatchInPlace`) is a variable of its own
(`test/cases/module/module_debug_names.cone`, `test/debugger/`).

**Variables (`genlDiVar`, `genlDiType`, `genlDiSubroutine`).** A `--debug` build (not a release
build, not a GPU's) gives each parameter (`genlParmVar`) and each `let`/`var` local
(`genlLocalVar`) a `DILocalVariable` and a declare record bound to the stack slot that holds it, in
the function's subprogram, at the variable's own line. Only a type debug info can describe exactly is
described: the number types, `bool` (a byte, `DW_ATE_boolean`), `char`, and a plain struct: not a
trait or enum, no generator frame or padding, so its LLVM struct's elements are its
fields one for one (a generic instance is such a struct, named as a diagnostic spells it,
`Dict[str, i64]`, `genlDiSpell`; so is a closure's hidden struct, `closure#N`, whose fields are
its captures named as the source names them); its members carry the data layout's offsets and
sizes. A member whose type is not described is left out of the member list, the struct's size
still the type's. A struct or enum is described once (`GenState.ditypes`): while its members are
made it stands in the table as a replaceable forward declaration
(`LLVMDIBuilderCreateReplaceableCompositeType`), so a type reached again through itself
(`next: Option[&Node]`, an enum arm pointing back at the enum) names that one description, and
the finished type replaces the forward declaration. Also described (`genlDiEnum`, the `ArrayTag`
and reference cases of `genlDiType`):
- A reference of any permission or region (`&T`, `&mut T`, `Rc[mut, T]`, `Uni[T]`, `Gc[T]`),
  and a raw pointer `*T`: a pointer type named as a diagnostic spells it, to the pointee's
  described type (to nothing, a `void *`, where the pointee is not described: a trait, a function
  signature, an opaque type, an arm of a nullable-pointer enum). The pointer addresses the value;
  an owner's region header (an `Rc` count before the value) is not described.
- A virtual reference (`&<Shape`, `Rc[<Shape]`; `genlDiRef`): the pair it is stored as, a struct
  named as spelled, `object` (a pointer to nothing: the concrete type is not known statically) at
  the pair's offset 0 and `vtable` at 8, a pointer to a struct named `<trait> vtable` (once per
  vtable, `genlDiVtable`) that follows the code generator's layout (`genlVtableType`): a member
  named for each method, a function pointer (named for the method, to a signature-less subroutine
  type) at its slot's offset, then `<field>.offset`, a `u32` where the trait has a field (the
  offset of that field in the object), and last `typerecord` (the implementer's type record, which
  only an owner reads), each at the data layout's offset in the vtable's LLVM struct.
- An enum arm as a type of its own (`Circle`, the target of `&Circle`; `genlDiArm`): a struct named
  for the arm, holding the enum's own fields (`tag`, the enum's enumeration, at its place) and the
  arm's fields, at the offsets of the arm's LLVM type; its size is the enum's, since every arm is
  padded to it. An arm of a nullable-pointer enum is stored as a bare pointer and is not described.
- A tuple: a struct named as written (`(i64, f64)`; a diagnostic says only `a tuple`) with members
  `0`, `1`, ... at the offsets of its LLVM struct.
- A SIMD vector (`Vector[f32, 4]`): an array type of its lane type with the vector flag
  (`DIFlagVector`, `LLVMDIBuilderCreateVectorType`), one subrange of its lanes, of the size and
  alignment LLVM gives the whole. A vector of `bool` lanes (a comparison's mask, `<N x i1>`) is not
  described: its lanes are single bits.
- A slice and a reference that carries its body's length (`&Array[T]`, `&str`): a struct named
  as spelled, `ptr` (a pointer to the element's type) and `len` (`usize`) at the offsets of the
  LLVM pair.
- `List[T]`, `String`, `Dict[K, V]` and any other generic struct are the structs they are
  (the `ptr`, `used`, `cap`, `region` of a `List`); the elements beyond the pointer are not
  expanded.
- A fixed array by value: an array type of its element's described type, one subrange per dimension.
- An enum whose arms hold nothing: an enumeration type over its tag's integer (`u8`, `i32`, ...),
  named for the enum, with every arm's name and number.
- Any other enum, `Option[T]` and any other generic enum included: a struct named as a
  diagnostic spells it (`Option[i64]`) of the enum's size, holding `tag` (an enumeration named
  `<enum>.tag`) at the tag's offset in the enum's LLVM type, and `payload`, a union of one struct
  per arm that holds something, each named for the arm, holding the arm's own fields at the offsets
  of the arm's LLVM type (counted from the union's start, the first byte any arm uses). DWARF's
  variant part is not used, since CodeView has none.
- A nullable-pointer enum (`NullablePtr`: an `Option` of a thin reference or pointer, stored
  as the pointer with null for the empty arm; the only niche layout Cone has): a pointer type
  named as the enum is spelled, pointing at the type its reference points at. One of a fat
  reference (a slice, a virtual reference) is stored as that pair: a struct named as the `Option`
  is spelled (`Option[&<Shape]`) with the pair's members, a null `object` or `ptr` meaning `None`.

Still not described: a future or actor (a variable of one gets no description, rather than a wrong
one; as a field its struct's size stays right), a vector of `bool` lanes, a struct whose LLVM
type is not its fields one for one (a generator frame, padding), the elements behind a `List`'s,
`Dict`'s or `String`'s pointer, a method's signature behind a vtable's function pointer, and an
owner's region header. Left out
too: a generator step's parameters (`genlGenBegin` may move a variable of its into the frame),
locals of an inline function's expansion, which are the caller's slots (`GenState.inlinedepth`),
and a match binding or generator frame variable, which has no slot of its own. A function whose
return type (or `void`) and every parameter's type are described has its real subroutine type;
any other keeps the empty one. A release build emits none of this, so its object does not change.
The debug pipeline promotes no slot (section on the pass pipeline), so each declare reaches the
object and a debugger reads the variable from its stack slot anywhere in the function.

The environment variable `CONE_LLVM_OPTIONS` hands LLVM command-line options,
separated by spaces, parsed by `genlLLVMOptions` before any LLVM context
exists: in `genSetup` for a compile, and in `genlLtoLink` for the ThinLTO
link, whose code generation they then reach too. It is a testing aid, for
LLVM's own debugging options, which the C API has no call for.

**Cross-module linking works for a library built on its own, and nothing
else.** A symbol is spelled from its owner chain, and the root module
contributes no name to it — [Names and Namespaces](../../../../doc/design/names-and-namespaces.md),
"Symbols". So compiling `modulesub.cone` directly makes it the root and emits
`@scaleInt`, bare and internal; compiling a `main.cone` that imports it makes it
an imported module and emits `@_CNvC9modulesub8scaleInt`, `modulesub.scaleInt`.
The two object files never resolve against each other. A library built from a
build description settles both halves: its root is named, so `modulesub` built
that way emits `@_CNvC9modulesub8scaleInt` itself ([module](../nodes/module.md),
"A described build"), and it exports that definition (`dclIsExported`), so an
importer's `declare` resolves against it at link. `module_build_link` compiles
a package alone, compiles a program against the include file the package's
compile generated ([module](../nodes/module.md), "Generating the include
file"), links the two objects and runs the program. A generic's instances and the
vtables both objects build are defined in each, `linkonce_odr`, and merge at
link: the scenario instantiates a generic function and a generic type in the
package and in the program, at a type argument both use and at one only the
program uses, and tests in the package a virtual reference the program built.

**The relocation model is PIC for a library, for `--pic`, and by default for a
Linux triple.** `genlCreateMachine` asks LLVM for position-independent code when
`opt->pic` or `opt->library` is set, or when the triple names `linux` and
`--nopic` (`opt->nopic`) was not given: Ubuntu's `cc` links a position-independent
executable, which refuses an object that is not (`R_X86_64_32` against `.rodata`).
Every other target keeps LLVM's default model.

**A SPIR-V triple emits a SPIR-V module, `.spv`.** `--triple=spirv64-unknown-unknown`
is SPIR-V's OpenCL form (physical addressing, the `Kernel` capability) and
`--triple=spirv1.6-unknown-vulkan1.3` its Vulkan form (logical addressing,
`Shader`). `genlCreateMachine` initializes every target the LLVM build holds;
`genSetup` marks a triple starting `spirv` a GPU target (`ConeOptions.gpu`),
which flow reads too (`flowGpu`), and one naming `vulkan` the Vulkan form
(`ConeOptions.vulkan`), whose `usize` is 32 bits: it addresses logically, with
no pointer to measure, and WebGPU has no 64-bit integer. Functions over
numbers, structs, arrays held in structs and enums, with calls, branches,
early returns, loops, references to locals, to parts of them and to module
globals, structs holding references, and string literals, come out at every
optimization level as a module SPIR-V's validator accepts in its universal
environment. A compute entry point is a kernel, valid in the Vulkan
environment, slices and all ("Compute entry points", below).

**A GPU types each pointer by the memory it points into**, its kind: SPIR-V's
storage class, LLVM's address space. Every Cone reference is address space 0,
while the data layouts put a global in another (`G1`, `CrossWorkgroup`, in the
OpenCL form; `G10`, `Private`, in the Vulkan one). The kind is not written in
Cone, nor carried in a reference's type; it comes from the origin, the way
HLSL's compilers settle it:

- **At the origin**, a global's address, a string literal's or a constant
  array's, is cast to address space 0 where it is taken (`genlFlatAddr`), so
  the IR is well typed whatever it is handed to.
- **Every call is inlined.** `genlGpuCalls` marks every function this object
  defines `alwaysinline`, and the GPU pipeline runs the always-inliner at every
  optimization level, `--debug` too; an internal function is then gone. Once
  inlined, each borrow has one origin, and one function used with a local and
  a global is in effect a copy per kind, with no instancing in Cone.
- **Structs and arrays break into separate values** (`sroa`), so a struct
  holding a reference dissolves into locals: logical addressing keeps no
  pointer in memory. It runs twice, `instsimplify` between: the struct of
  borrows a closure literal builds is first one value whose parts only
  `instsimplify` extracts, and only then is a local it borrows, a slice
  parameter's, a candidate to break up. With the first run alone the closure's
  slice is read through a pointer loaded from memory, and the kernel's indexing
  of it is refused (`ErrorGpuSliceOrigin`).
- **LLVM's address-space inference** (`infer-address-spaces`) then gives each
  use its origin's space back. It rewrites only casts into the target's flat
  space, which for the OpenCL form is 4, `Generic`; `genlLLVMOptions` names 0
  the flat space for both forms (`-assume-default-is-flat-addrspace`).

What inference cannot settle LLVM does not report: a choice of pointer becomes
an invalid `select` or a `Generic` pointer, and only the validator sees it. So
what would leave a pointer unsettled is refused before generation, in Cone's
terms: a reference chosen at run time (`ErrorGpuRefChoice`) and an array
holding references indexed at run time (`ErrorGpuRefIndexed`) by the loan walk
([Flow Analysis](flow.md), "GPU targets"); a global holding a reference
(`ErrorGpuRefGlobal`, `genlGloVar`) and a function calling itself, which no
inliner removes (`ErrorGpuRecursion`, `genlGpuCalls`), here.

**What a GPU has none of is refused where it is written**, in type check, as
`ErrorGpuUnavailable` (the closure forms of the first two, `ErrorGpuClosureRef`,
are in [closure](../nodes/closure.md)): a borrow of a function, `&name`
(`borrowTypeCheck`), since the calls are inlined and a pointer to code would be an
indirect call; a reference converted to a virtual reference (`iexpCoerceShape`,
the `ConvSubtype` case), whose table of code pointers LLVM's SPIR-V backend
crashes on (its `SPIRV legalize pointer cast pass`); and an allocation, a construction or
`trynew` of an owner (`allocateValueCheck`), whose allocator call becomes an
import the Vulkan form does not allow (`Capability Linkage`). Also an owning
reference type written at all, `Uni[T]`, `Rc[T]`, `Arc[imm, T]`, `Rc[Rwcell, T]`
(`refTypeCheck` and `refvirtTypeCheck`, `refGpuOwnerCheck`), in any declaration but
the type a construction names, which `allocateValueCheck` reports as the allocation it
is (`refNewTypeWritten`); a function reference can still arrive as a parameter
of a function and be passed about, and nothing can make one.

Threads are refused at their syntax: an `actor` declaration
(`parseActorRuntime`, at parse, before the import of `actors` is looked for), a
`parallel each` (`parRuntime`) and an `await` (`awaitTypeCheck`). A call of a
function defined elsewhere (`extern`: libc's allocator, files and streams, a
program's own declarations) is refused in `fnCallFinalizeArgs`, since a GPU has
no operating system and no C library, unless it is core's (`panic` is recorded,
`genlGpuPanic`) or the C library's math (`genlGpuIsMathSymbol`, the table
`genlGpuMath` lowers by). A C binding's inline function that calls what it wraps
(`libc.errno()`) makes the call in a `@c` module, whose own bodies are not
refused, and the call is refused where a kernel reaches it, in
`genlFnCallInternal`, which reports it at the call inside the binding. Core's own
source is exempt from the owner and call refusals (`flowGpuRefuses`): its
regions are written with the owners and the allocator, reached only by an
allocation or an owner that is refused where written.

**LLVM 23's SPIR-V backend takes only some shapes of IR**, and on the rest it
crashes, in its own passes, or emits a module the validator refuses. With
opaque pointers it types a pointer by the address computations made from it,
and it expects structured control flow and no struct moving whole through
it. So the GPU pipeline and what follows it keep to those shapes:

- **Addresses stay typed.** The pipeline folds with `instsimplify`, not
  `instcombine`, which rewrites a field's address as a byte offset from its
  struct's (`getelementptr i8`), and `genlLLVMOptions` turns off two code
  generation passes made for a CPU: loop strength reduction, which walks an
  array in a loop by a pointer stepped a byte count at a time, and
  CodeGenPrepare, after which a field's address computed from a parameter in
  one block and used in another crashed the pointer-cast legalisation. LLVM
  also drops an address computation whose indices are all zero (instsimplify,
  GVN and the inliner each fold it), so a struct's first field is read
  through the struct's own pointer and its array field indexed from it, and
  the backend indexes the struct itself; `genlGpuRetypeFn` puts the zero
  indices back, from the type an alloca, a global, an address computation, a
  storage buffer's element or a parameter's uses say the pointer points to,
  for a load, a store, an address computation or an atomic operation (an
  `Atomic[u32]`'s number is its first field). GVN does the opposite too:
  an array field's address and its first element's are one number, so it
  takes the one for the other, and the array is then indexed from its first
  element's address; `genlGpuRetypeFn` drops the trailing zero indices that
  made it the element's. And an address computed from
  another made in another block (a field of a parameter's field, read by an
  inlined method after two early returns) crashed the pointer-cast
  legalisation; `genlGpuGepChainsFn` computes such an address in one step
  from where the other starts, as instcombine would, or, when it steps from
  the other rather than into it, computes the other again beside it.
- **The control flow is structured** (`structurizecfg`, last in the
  pipeline, run by itself after the kernels are settled): each branch merges
  before the next is taken. The backend's own structurizer leaves a chain of
  three early returns, or a loop's body returning early from within a
  branch, as a module the validator refuses, and with CodeGenPrepare on, the
  latter crashed it. A function it structures has one return, so a kernel's
  returns, one for each failed check, are made one (`genlGpuOneReturn`).
  `structurizecfg` takes no switch: it leaves each of a switch's branches a
  `br i1 undef`, which the validator accepts and the GPU runs as it pleases.
  simplifycfg makes a switch of an if-else if chain on one integer, so
  `lower-switch` makes each switch a tree of comparisons just before it
  (`module_target_spirv_switch`). And `structurizecfg` wants every loop
  entered through a preheader, as LLVM's own GPU pipelines hand it loops:
  given one entered straight from a conditional branch (a loop inside an
  `if`, one of whose exits, a failed check, reaches the kernel's one return
  another way), it made the loop's back edge `br i1 true` to its exit, so the
  loop ran once and what followed it was skipped, in a module the validator
  accepts. simplifycfg folds away the empty block before such a loop, so
  `loop-simplify` gives each loop its preheader again just before
  `structurizecfg` (`module_target_spirv_loop_in_branch`, and gpusample's
  `loops` test on a GPU).
- **A struct or array is loaded from or stored into a storage buffer a scalar
  at a time** (`genlGpuBufferAccess`, after the pipeline): the backend gives
  the buffer's laid-out struct and a local's two SPIR-V types, and a whole
  one's store between them is a pointer cast the validator refuses.
- **A struct or array value is carried as its scalar leaves**
  (`genlGpuAggregates`, after the pipeline). A phi of a struct crashed the
  backend when an incoming value was a parameter (geomath's `Vec4.normalize`,
  an `if` choosing between `self` and a new vector), and broke dominance when
  one was a constant (an `Option` returned early) or when the value was made in
  a loop and used after it; and the backend breaks a function returning a
  struct taken whole out of another. So a phi or select of one becomes one per
  leaf, inserting and extracting parts only renames leaves, a parameter, load
  or call making one has its leaves extracted just after it, and a use taking
  it whole (a return, a store, a call) gets it rebuilt just before. One of
  more than 256 leaves is left whole.
- **`--asm` emits from a copy of the module, by a target machine of its
  own**, since the backend rewrites the module it emits and crashes emitting
  it again, and keeps what it learns of a module in the machine's subtarget,
  keyed by addresses: a second module emitted by one machine, the copy
  disposed between, failed instruction selection in about 3 compiles in 100
  (`genlOut`, `genlGpuOut`).

Where the backend still crashes, `conec` says where, as `llc` does: `genSetup`
enables LLVM's pretty stack trace, so the crash names the pass and the
function it was in.

`genlLLVMOptions` also turns machine CSE off on a GPU target: LLVM 23's SPIR-V
backend lets it hoist a computation a loop header's two successors share into
the header, after the `OpLoopMerge` already placed there, which must come just
before the branch, so the release build of such a loop was a module the
validator refused.

### Compute entry points

**A compute entry point is a kernel beside its function** (`genlgpu.c`). A
function declared `@compute(x, y, z)` (the parser reads the size; type check,
`fnDclComputeCheck`, its signature and what its buffers hold;
[conc-gpu](../../../../doc/manual/conc-gpu.html)) is generated as every
function is, internal and inlined, and on the Vulkan form `genlComputeEntry`
makes the kernel: an LLVM function of no parameters named as the Cone function
is (which, if its symbol is the same, takes `.body` after its name), marked as
Clang's HLSL marks a compute shader (`"hlsl.shader"="compute"`,
`"hlsl.numthreads"="x,y,z"`, which LLVM's SPIR-V backend reads for
`OpEntryPoint GLCompute` and `LocalSize`), and external, so a compile that is
no library keeps it. It fills each parameter and calls the function:

- core's `Invocation` from LLVM's SPIR-V built-in intrinsics
  (`llvm.spv.thread.id`, `.thread.id.in.group`, `.group.id`,
  `.flattened.thread.id.in.group`, `.num.workgroups`);
- a slice from a storage buffer: a handle (`llvm.spv.resource.handlefrombinding`,
  a `spirv.VulkanBuffer` of a run-time array of the element, storage class 12,
  written or not), set 0, the binding its place among the buffer parameters;
  the slice's pointer its first element's (`llvm.spv.resource.getpointer`,
  address space 11, cast to the flat 0), and its count the run-time array's
  length;
- a struct by value from a buffer of one (`getbasepointer`), a scalar at a
  time.

A binding's name, which the backend reads from a constant global and keeps one
variable per, is `<kernel>.<parameter>`, held as 32-bit words so that the
module asks for no 8-bit integers.

**The count is SPIR-V's `OpArrayLength`, which LLVM 23 cannot select**: its
`getdimensions` intrinsics are for images. So the kernel calls
`cone.arraylength.<kernel>.<binding>`, a function declared and never defined
(`memory(none)`, so an unused one goes), and `genlGpuOut` emits the module to
memory and `genlGpuPatch` rewrites it before it is written: each call to such
a function (`OpFunctionCall`, five words) becomes `OpArrayLength` of the
handle it was handed (the variable's copy), member 0 (five words), and the
declarations, their names and linkage decorations go, with the `Linkage`
capability when nothing else is imported. `--asm` writes LLVM's assembly,
which shows the calls (and the decorations against contraction, below).

**A failed check records itself and leaves the kernel.** On a GPU target
`genlPanic` calls `cone.gpu.fail(kind, file, line, value)`, declared and never
defined, instead of conestd, and a call to core's `panic` (conestd's
`cone_panic`, which `assert`, `unreachable` and `todo` call) becomes the same
call (`genlGpuPanic`), its message dropped. Once the GPU pipeline has inlined
everything into a kernel, `genlGpuEntries` settles it, between the pipeline's
two halves, before its control flow is structured:

- **Each failure call becomes a record and a return** (`genlGpuRecord`). The
  error buffer is the read-write storage buffer bound after the last buffer
  parameter, eight words: the count of invocations that failed, added to by
  `atomicrmw add` (device scope, acquire-release, which Vulkan asks of a
  storage buffer's atomic); then, written only by the invocation that made
  the count 1, the kind (1 index, 2 range, 3 panic, 4 allocation), the
  source file's id, the line, the invocation's global id, and the index or
  the range's end. The file's id is its place in the module's list of source
  files (`genlSrcFileId`), read from the global holding its name that the
  call was handed, through casts, selects and phis; `genlGpuPatch` lists the
  files in the module as OpSourceExtension `"cone.file <id> <name>"`. Then
  the invocation returns. The checks are kept in every build.
- **Each step by pointer arithmetic is folded into an access chain**
  (`genlGpuSlices`, `genlGpuFold`): an address computation whose first index
  is not zero, as indexing a slice or cutting one is, steps from what the
  slice's pointer came from, found through casts and through the insertions
  and extractions of a struct that carried it (`genlGpuPartOf`). From a
  buffer's element, it is the buffer's element that many on
  (`getpointer` with the indices added); from a fixed array, all of it or as
  its first field however deep (an alloca, a global, an address computation,
  a buffer's struct), the array indexed; from an element of a fixed array,
  that element's index added to. From anything else it is refused,
  `ErrorGpuSliceOrigin`, at the node the computation was made for, which
  generation marks on it (`genlGpuSite`, metadata `cone.site`, an index into
  `GenState.gpusites`). A reference chosen at run time was refused before
  generation (`ErrorGpuRefChoice`).

The second half (`globaldce`, `infer-address-spaces` again, for what the
folding made, `instsimplify`, `adce`, `lower-switch`, `loop-simplify`, `structurizecfg`) follows. A library
compiled for a GPU makes no kernel of a function that is no entry point: its
failure calls stay calls to a function the module imports, and a slice
indexed in it has nothing to be folded into.

An entry point compiled for the OpenCL form is refused
(`ErrorComputeTarget`), and two of one name in a compile
(`ErrorComputeAttr`), since a dispatch finds a kernel by its name.

### The C library's math

**No GPU has the C library, so its math is the GPU's own** (`genlGpuMath`,
called by `genlFnCallInternal` before a call or an inline body is
generated). A call to a function whose C symbol is one of the C library's
math functions, `libc`'s bindings or any `@c` declaration of the same
symbol, its arguments of the type the name says (`float` with an `f` after
it, else `double`), is on a GPU target the LLVM intrinsic of the same
meaning, which LLVM 23's SPIR-V backend selects as GLSL.std.450's extended
instruction: `sqrt`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`,
`exp`, `log`, `pow`, `fabs`, `floor` and `ceil`, each `llvm.<name>`; `fmod`
is `frem`, SPIR-V's OpFRem, whose sign is x's, as C's is. `fabsf`, which
`libc` writes inline as `fabs` widened and narrowed (the UCRT has no symbol
for it), is caught before its body is expanded, so the module asks for no
64-bit float. The OpenCL form selects OpenCL.std's instructions for the same
intrinsics. The CPU is untouched, and the C library is called there. Core's
`sqrt`, `sin` and `cos` methods are `llvm.sqrt`, `llvm.sin` and `llvm.cos` on
every target, and so are a number's `abs`, `min`, `max`, `clamp`, `floor`, `ceil`,
`round` and `fma` (their LLVM intrinsics, [intrinsic](../nodes/intrinsic.md)), which the
SPIR-V back end selects as `FAbs`, `NMin`, `NMax`, `Floor`, `Ceil`, `Round` and `Fma`
(`SAbs`, `SMin` and `SMax` for a signed integer): `module_target_spirv_numbers`. A float's
`tan`, `asin`, `acos`, `atan`, `atan2`, `exp`, `exp2`, `ln`, `log2`, `log10`, `pow`, `sinh`,
`cosh` and `tanh` methods are likewise their intrinsics (`Tan` to `Tanh`, `Log` for `ln`;
`log10` is `Log2` times a constant); `trunc` is `Trunc`; `copysign` (bit operations, the back
end not selecting `llvm.copysign`), `hypot`, `cbrt` and `powi` are formulas there
([intrinsic](../nodes/intrinsic.md)): `module_target_spirv_floatmath`. `isNaN`,
`isInfinite` and `isFinite` are integer comparisons of the value's bits there, with no
float comparison a driver could assume the answer of: `module_target_spirv_floatclass`,
and run on a GPU by `packages/gpuwork/tests/kernels.cone`.
**A kernel's float `min`, `max` and `clamp` do not keep the NaN ruling (a stated
exception, design chat and Jon, 6 Nov 2026).** The CPU propagates NaN: a float's `min`,
`max` and `clamp` are `llvm.minimum` and `llvm.maximum`. On SPIR-V the back end selects
`NMin` and `NMax` for those same intrinsics (read from `--asm`), which give the other value
where one is a NaN. So the NaN and the `-0.0` answers of the CPU's `min`, `max` and `clamp`
are not promised in a kernel. None of this has been run on a GPU;
`module_target_spirv_numbers` pins only the instructions selected.

**IEEE comparisons in a kernel** (`genlGpuFloatPreserve`). Vulkan lets a driver assume a
float is never a NaN or an infinity, and the sign of a zero not matter, unless the module
declares `SignedZeroInfNanPreserve`: undeclared, the RTX 4060 answered `t != t` false and
`t == t` true for a NaN out of `trunc`, `floor`, `ceil`, `round`, `sqrt` or `fma`. A module
with 32-bit floats declares it for 32 bits, one with 64-bit floats for 64, on every entry
point, with its capability (before SPIR-V 1.4, with `SPV_KHR_float_controls`); a module with
neither declares nothing. LLVM 23's backend writes the execution mode from
`!spirv.ExecutionMode` metadata but not the capability, so both are added to the emitted
module, and to `--asm`'s text (`genlGpuFloatPreserveAsm`): `module_target_spirv_floatpreserve`,
`module_target_spirv_nopreserve`, `module_target_spirv_floatclass`, and the `compares` kernel
of `packages/gpuwork/tests/kernels.cone` on a GPU. It is a device property
(`shaderSignedZeroInfNanPreserveFloat32` and `64`), not a feature to enable; Vulkan forbids
the mode where it is false (VUID-RuntimeSpirv-shaderSignedZeroInfNanPreserveFloat32-06294,
...Float64-06295), and `gpu`'s `createShaderModule` refuses such a module
(`floatModesOffered`, `packages/gpu/src/features.cone`).

`module_target_spirv_math` pins the intrinsics and the instructions (its
`asm` check reads `--asm`'s `.spvasm`). The double forms of `sqrt`, `fabs`,
`floor`, `ceil` and `fmod` are valid at 64 bits, with the `Float64`
capability; GLSL.std.450 has no 64-bit trigonometry, `exp`, `log` or `pow`,
and the validator refuses a module that calls one. `copysign` and `ldexp`,
which `libc` does not bind, have intrinsics LLVM 23's backend cannot select.

What each computes, against the CPU's C library, was measured on an RTX 4060
over 65,536 arguments a function: `fabs`, `floor` and `ceil` bit for bit;
`fmod` bit for bit as the driver compiles it; `sqrt` within 1 ulp; `asin`,
`acos`, `atan` and `atan2` within 2; `exp` within 8 over [-10, 10]; `pow`
within 27; `log` within 87 ulp near 1, where it is near 0; `sin` and `cos`
within 4e-7 absolute in [-pi, pi], 1e-5 in [-100, 100]; `tan` within 4e-5 in
[-1.5, 1.5]. Vulkan's own bounds are in the [conc-gpu](../../../../doc/manual/conc-gpu.html).

**Every float operation but the remainder is decorated `NoContraction`**
(`genlGpuNoContraction`), as slangc's `-fp-mode precise` does, so no driver
fuses a multiply and an add into one rounding or reassociates, and each is
rounded on its own as the CPU rounds it. Undecorated, the RTX 4060's driver
fuses: noise's `fbm3`, all adds, multiplies and `floor`, matched the CPU at
52,304 of the bake's 262,144 voxels (within 1.2e-6); decorated, at all of
them, value and derivatives. LLVM 23's backend emits no such decoration from
IR (neither `!spirv.Decorations` metadata on an instruction nor
`llvm.spv.assign.decoration` on a value reaches the module), so it is added
to the emitted module after `genlGpuPatch`: an `OpDecorate <id>
NoContraction` for the result of each `OpFNegate`, `OpFAdd`, `OpFSub`,
`OpFMul`, `OpFDiv`, `OpVectorTimesScalar`, the matrix products,
`OpOuterProduct` and `OpDot` (every arithmetic instruction on floats SPIR-V
has), after the module's last annotation. `OpFRem` and `OpFMod` are left
free: the CPU's `fmod` is exact, and the RTX 4060's remainder matched it bit
for bit undecorated and at 62% of arguments decorated (within 3.8e-6), the
driver's own expansion of it needing the fused multiply-add. `--asm`'s text
gets the same decorations (`genlGpuNoContractionAsm`), so the `asm` check
target sees them (`module_target_spirv_nocontract`, and
`module_target_spirv_nocontract_frem` for the remainder). It is always on,
with no switch to turn it off; the bake's dispatch took about 9% longer
(100 to 109 microseconds for 64^3 voxels on the RTX 4060). `NoContraction`
needs the `Shader` capability, so the OpenCL form cannot carry it; that form
has no kernels (an entry point there is refused), and its own equivalent,
the `ContractionOff` execution mode, would go on a kernel's entry point.

The CPU never fuses: generation marks no float operation `contract` or fast
and emits no `llvm.fmuladd`, and LLVM's target machine fuses only those
(`FPOpFusion::Standard`, the default the C API leaves), so `--cpu=native`
on a CPU with FMA instructions emits `vmulss` and `vaddss`, no `vfmadd`, as
`generic` does.

Cone's own math (`genlConeMathName`, `genlCallConeMath`, row 1008): on a CPU
target the `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `sinh`, `cosh`,
`tanh`, `exp`, `exp2`, `ln`, `log2`, `log10`, `pow`, `hypot`, `cbrt` and `powi`
methods of an f32 or f64 (and each lane of a vector) are calls to conestd's `cone_sinf`,
`cone_sin`, ... `cone_powf`, `cone_pow`, `cone_powif`, `cone_powi` (`packages/conestd/math32*.cone` from
CORE-MATH, `math64*.cone` from musl 1.2.5), declared `memory(none) nounwind
willreturn`, so a call is still hoisted and shared as the intrinsic's was.
With no fusing and these functions' own bits, every CPU target gives the same
bits. The name is Cone's own, so LLVM neither folds a call on literals with the
build machine's libm (a `sin(1.5)` stays a call) nor rewrites `sin` + `cos` to
`sincos` or `pow(x, 0.5)` to `sqrt`. The GPU path and `--wasm` keep the LLVM
intrinsics (a WebAssembly program does not link conestd). The functions' known
error (`test/cases/intrinsic/intrinsic_math_bits` pins the bits): f32 correctly
rounded (0.5 ulp); f64 sin 0.78, cos 0.77, tan 0.87, atan2 1.41 (musl's own,
accepted; a tighter atan2 is a later item), exp 0.507, ln 0.517, pow 0.506, each
over 200,000 inputs a range against mpmath at 200 bits; asin 0.85, acos 0.86,
atan 0.75, exp2 0.51, log2 0.54, log10 0.68, sinh 1.75, cosh 0.98, tanh 2.07,
hypot 0.82, cbrt 0.67 (musl's own bounds, in 100,000 inputs a range; the f32
ones were compared over all 2^32 inputs, hypot over 2^31 pairs, with CORE-MATH's
C, so they are its correctly rounded results). `powi` is square and multiply
(compiler-rt's loop; a negative exponent is 1 over the power), exact to the
multiplies' rounding and the same on every IEEE target. Not covered: `fma`
(`llvm.fma`, a call to the platform's `fmaf`/`fma` on a generic x86-64, correctly
rounded wherever that is; the port itself uses fma only in f32 `pow`, which calls
no libm: `cone_powf` picks, by `mem.cpuHas("fma")`, a `@target("fma")` body whose
fmas are the instruction or one calling conestd's integer `cone_fmaSoft`,
`mathfma.cone`, with the same bits; `intrinsic_fma_paths`). On `--wasm`, `hypot` and `cbrt` still call the C
library by name (`genlCallLibm`), `powi` stays `llvm.powi`.

Speed (row 1210, lane 1773, 5 Dec 2026; ms per 20M calls, median of 5 rounds, min
to max in brackets, CPU load 2-8% at the end of each round, run under
`loaded-run -LrTimed`; `C` is the same algorithms in C, musl
1.2.5 and CORE-MATH built by MSVC `/O2 /fp:strict`, `master` is Cone before this
change, `now` after it):

| function | C | master | now |
|---|---|---|---|
| f64 sin | 108 (107-109) | 279 (274-282) | 110 (108-111) |
| f64 cos | 109 (108-109) | 277 (275-283) | 106 (104-109) |
| f32 pow | 289 (276-299) | 487 (475-500) | 338 (336-347) |

Two changes made it. In f64 `sin` and `cos` the reduced argument (a three-field
struct from `m64_remPio2Near`) was copied to a fresh stack slot for the by-value
argument of `m64_sinOf` / `m64_cosOf`, a 16-byte load across two 8-byte stores
(a store-forwarding stall); those two are now `inline`, and the copy is gone. In
f32 `pow`, `m32pFma` was a software emulation of fma (Dekker product, TwoSum,
round to odd; called on the fast path); it is now the `fma` method, which on a generic x86-64 is
a call to the platform's `fma` (hardware fma needs `--cpu` with FMA: compiled
for the native CPU the same source ran 300, equal to C, but conestd is built for
a generic x86-64; row 1230 then gave `pow` the instruction through
`@target("fma")` and a software fma for CPUs without it). Every other function was
already within 10% of C (tan, atan2, exp, ln, f64 pow, the f32 ones).

**A signed integer remainder is never `OpSRem`** (`genlGpuSignedRem`, after
`genlGpuAggregates`). The RTX 4060's driver computes `OpSRem` and `OpSMod`
unsigned, whatever the signedness of the integer type the module declares:
`-7 % 3` came back 0, the remainder of 4294967289, and `5 % -3` came back 5.
It computes `OpSDiv` correctly, and the Intel UHD 770's driver computes
`OpSRem` correctly. So each `srem` is made `a - (a sdiv b) * b`, an `OpSDiv`,
`OpIMul` and `OpISub`, after the pipeline: instcombine folds that expansion
straight back into an `srem`. An unsigned remainder is `OpUMod`, as it was
(`module_target_spirv_srem`; `gpusample`'s `intops` test runs it on the GPU).

### What invocations share

**Invocations share a storage buffer and a `@workgroup` global**
(`genlgpusync.c`; [conc-gpu](../../../../doc/manual/conc-gpu.html#atomics)).
A buffer of `Atomic[u32]` or `Atomic[i32]` is a run-time array of core's
`Atomic` struct, one `i32` wide, and an atomic method is core's: a call to
mem's intrinsic on `self as *T`, the same `atomicrmw`, atomic `load` or
`store` or `cmpxchg` as on the CPU (`genlAtomicIntrinsic`, which on the Vulkan
form marks it with its call, `genlGpuAtomicSite`, unless the call is core's
own). A `@workgroup` global (`DclWorkgroup`) is made in address space 3,
SPIR-V's Workgroup storage class (`genlGloVarName`, `genlGpuGlobalSpace`), its
initializer `undef`, an `OpVariable` with none: a workgroup's copy starts
undefined, and a zero initializer would need Vulkan's
`shaderZeroInitializeWorkgroupMemory`. Its address is cast to the flat space
where it is taken, as any global's, and inference gives each use space 3 back:
a borrow of it has the Workgroup kind by its origin. On the CPU it is an
ordinary global, zero.

**Each atomic is settled after the pipeline** (`genlGpuAtomics`, once
`genlGpuAggregates` has run, over every function), when each pointer has its
origin's space:

- **its scope is its memory's**: `syncscope("device")` in a storage buffer
  (11), `syncscope("workgroup")` in workgroup memory (3). One left at LLVM's
  system scope would be SPIR-V's CrossDevice, which Vulkan refuses; the error
  buffer's count has its scope already;
- **sequential consistency is acquire-release** (a load's acquire, a
  store's release): Vulkan's validator refuses SequentiallyConsistent
  semantics outright (`VUID-StandaloneSpirv-MemorySemantics-10866`);
- **an atomic at a constant place** (a scalar `@workgroup` Atomic, a
  workgroup array's element at a constant index) is reached by an address
  computation that is an instruction (`genlGpuAtomicConstPtr`): LLVM folds a
  constant address of offset zero into the global itself, and the backend's
  pointer-cast legalisation crashed on an atomic through a pointer to the
  global's struct or array. The computation is built with a frozen first
  index, which nothing folds, and the constant put back; the first index steps
  the pointer and indexes no type, so the instruction's result type is known;
- **a compare-and-swap is `llvm.spv.cmpxchg`** (`genlGpuCompareSwap`): LLVM
  23's SPIR-V backend crashed on `cmpxchg` in every form measured, in its
  pointer-cast legalisation. The intrinsic, which the backend's own
  instruction emission makes of a `cmpxchg`, takes the pointer, the value
  expected, the value to store, the scope and the two semantics, written here
  (the failure's acquire, or none for relaxed), and answers the value seen;
  whether it stored is that value compared with the one expected. The
  replacement erases the `cmpxchg` and the `extractvalue`s that take its pair
  apart, which usually follow it, so the walk over the block goes on from the
  instruction before the `cmpxchg` and not from one held beforehand (a read of
  freed memory there crashed `module_target_spirv_atomics` on Linux with
  signal 11 in `LLVMGetNextInstruction`; it was never LLVM's backend);
- **in a kernel, one on memory no other invocation reaches** (a local
  `Atomic`, a global not `@workgroup`, the Private space 10) is refused,
  `ErrorGpuAtomicPlace`, at mem's call where the program wrote one, else once
  at the kernel; Vulkan allows atomics only on shared memory. Outside a
  kernel (a library's function taking a reference) the memory is not known,
  and its scope is the device's.

**Two things LLVM 23's SPIR-V backend writes wrongly are put right in the
emitted module** (`genlGpuSyncPatch`, before `genlGpuPatch`). A relaxed
atomic's semantics carry the storage class's bit (UniformMemory or
WorkgroupMemory) with no ordering, which Vulkan refuses
(`VUID-StandaloneSpirv-MemorySemantics-10871`); each such operand is made a
constant 0, None, added after the 32-bit integer type if the module has none.
And after `OpAtomicCompareExchange` the backend inserts the result and its
comparison into a value of the scalar type the intrinsic is declared with,
which no module may hold: the first insertion goes, and the second becomes an
`OpCopyObject` of the result, which is what every use of it wants. `--asm`
writes LLVM's assembly, before either.

**`workgroupBarrier()` and `storageBarrier()`** are core's intrinsics,
expanded by `genlGpuBarrier` on a GPU target into
`llvm.spv.group.memory.barrier.with.group.sync` (`OpControlBarrier`,
Workgroup execution and memory scope, AcquireRelease | WorkgroupMemory) and
`llvm.spv.device.memory.barrier.with.group.sync` (Workgroup execution, Device
memory scope, AcquireRelease | UniformMemory | ImageMemory), the ones Clang's
HLSL makes; both are `convergent`, which keeps the inliner and the structurizer
from moving them.

**Barriers on the CPU.** A kernel's CPU twin may run a workgroup's
invocations one at a time, where a barrier has nothing to wait for, or on
threads, where it must wait for the others. So on a native target each barrier
is a call to the running thread's barrier hook, when it has one
(`genlCpuBarrier`): it loads conestd's thread-local `cone_barrierHook`, which
core's `setBarrierHook` sets and `clearBarrierHook` clears
(`packages/conestd/barrier.cone`), and only where it is not null loads
`cone_barrierCtx` and calls the hook with it and the kind, `i32 0` for
`workgroupBarrier` and `i32 1` for `storageBarrier`. The compiler declares the
two thread-locals itself, by their C names, as it declares `cone_gcframes`.
With none set a barrier costs the thread-local load (on Windows `_tls_index`,
the TEB's TLS array, the block, the value) and a not-taken branch; the
measured cost is in `conc-gpu.html#barriers`, "Barriers". The call is indirect, so no
alias analysis lets LLVM move an access to a `@workgroup` global, an internal
global whose address never escapes, across it: GlobalsAA's answer for an
internal global is only for a direct call. The hook being the thread's own
lets two twins run workgroups at once, each on its own threads, and a pool's
thread set it once. WebAssembly links no conestd, so there a barrier stays
nothing; with `--intrinsic-fallback` it is core's empty fallback body, as on
every target.

What does not work yet:

- A `@workgroup` global has one native copy, which nothing resets or poisons
  between workgroups, and a twin cannot find a module's workgroup globals. A
  GPU's workgroup memory starts undefined too, so a kernel that reads one
  before writing it is wrong on both; finding them (a named section, its
  bounds, a core function) would serve only a poisoning debug aid, and could
  not work on WebAssembly, so it is not planned. (`gpuwork`'s twin runs a
  kernel with barriers, found from `OpControlBarrier` in its entry point's
  call tree, a workgroup at a time, one thread an invocation, each thread's
  hook a real barrier, #337; a kernel without one, an invocation at a time.)
- An imported package's functions are left as imports where a build
  description compiles the package on its own, so a kernel calling one
  carries the `Linkage` capability, which Vulkan's environment refuses; found
  on the package search path, as a direct `conec` compile finds geomath, the
  package is compiled into the kernel's object.
- A library's function taking a slice, compiled for a GPU on its own, has its
  slice's elements reached by arithmetic, which the validator refuses: only
  in a kernel is there an origin to fold them into.
- A program with a `main` compiled for the Vulkan form crashes LLVM's SPIR-V
  backend ("No unique definition is found for the virtual register").

Also absent: a `&fn` value is a bare function pointer with no capture struct (a
closure that holds something is the struct type check makes of it,
[closure](../nodes/closure.md)). No exception handling or unwinding. Debug info describes
the variables of numbers, `bool`, `char` and plain structs only (above).

### Link-time optimisation (`--lto`)

`conec`'s `--lto` is opt-in and release-and-native only (`genSetup` clears it
for a debug, WebAssembly or SPIR-V compile, so a kernel is built as ever);
without it nothing here runs and the objects are the same. Congo's
`build --release` and `run --release` pass it to every compile of the build and
then run `conec --lto-link` over their outputs, unless told `--no-lto`; its
other commands do so only when told `--lto` (`tools/congo/README.md`).

**A compile** runs `thinlto-pre-link<O3>` where it would run `default<O3>`, and
writes `<name>.bc` in place of the object: bitcode with the ThinLTO module
summary and hash that a ThinLTO link reads (`genlWriteThinBitcode`,
`genllto.cpp`, because LLVM's C API writes bitcode with no summary). There is
no object, so `--asm` writes nothing for such a compile, and `.ir` is the
pre-link module. Two things differ in the module from the ordinary build's:
a local symbol (`internal`, `private`) has no COMDAT, and a debug-info build
carries the `Debug Info Version` flag. A local's COMDAT is named for it, and the
link renames a local it shares between modules (it must be promoted to a
global), leaving the COMDAT naming a symbol that is not there, which LLVM
reports as "Associative COMDAT symbol 'string.5' does not exist"; the flag is
what makes bitcode read back keep its debug info, and without it the PDB would
have no names.

**The link** (`conec --lto-link -o <dir> a.bc b.bc ...`, `genlLtoLink`,
`genlThinLink`) hands every module to LLVM's `ThinLTOCodeGenerator` at once and
writes `<dir>/<i>.obj` for the i-th. It takes the program's whole code, so a
function another package calls is inlined across packages, a generic instance
that only one module uses is internalised (and specialised on the one
function-pointer argument its callers pass), and the linker's `/OPT:REF` drops
what is left unreached, since the objects are made with a section to each
function and datum. The linker does not run LTO: no `lld` ships with the
toolchain this builds with, and `link.exe` cannot read bitcode.

**What the link must be told is kept.** `ThinLTOCodeGenerator` decides which
symbols a module exports from what the other modules *import* (inline), so a
function that another module calls out of line, or holds the address of in a
vtable or passes to `CreateThread`, is internalised and deleted from the module
that defines it, and the link fails on the caller's unresolved reference (112 of
them in the `clientbench` build, 30 modules, when only `main` is kept: methods
listed in vtables, such as `IoErrorKind.AlreadyExists.toText`, and functions
called out of line). `genlThinLink` therefore
tells it about every symbol one module defines and another refers to
(`crossReferenceSymbol`: dead only if every reference is optimised away), and
keeps `main` and every global with a C name (one not spelled `_C...`), since a C
object (the runtime; a C package) may call it by name and the link cannot see
that object. A symbol only a native object refers to, with a Cone name, is not
a case.

**It composes with `--private-instances`: not yet measured.** The size gate
decides, in each compile, which generic instance functions are the object's own
(`internal`) rather than shared (`linkonce_odr`); ThinLTO then sees the program's
whole code and could do what the gate does for any instance only one module uses,
and also for what the gate leaves shared. That the two overlap for the sort case
and not for a call across packages (a `Mutex` pair, actors' pingpong) is expected
from how each works and has no numbers behind it yet. The measurements are listed
in the branch's `build/HANDOVER.md`, and the change to the gate's default (PR
#1050) alters the answer, so they are taken with it. The gate costs no link time.

A build made so has a quicker clean build and a smaller program (measured
26 December 2026: 0.70-0.81 of the clean-build time on three programs,
executables 14-36% smaller). Its link is slower: the ThinLTO step keeps a cache
of the objects it made (`<output>/cache`), so a relink makes again only the
modules that changed or that import from what did, which after an edit to
`String.len` is nearly all of them (up to 3.7 times the rebuild without it).

## 8. Hazards

- **Some `LLVMBuild*` calls run with the builder outside any basic block** —
  `genlVtableImpl`, and a global's initializer. They work only because every
  operand constant-folds. A non-constant operand there would be catastrophic.
- **A string literal emits a fresh global per occurrence.** Nothing deduplicates
  them, and constant merging is not in the pass list.
- **A function nothing calls stays in the optimized module.** The new pass
  manager's inliner deletes only a function whose last call it inlined; the
  linker's `/OPT:REF` drops the rest, each being in a COMDAT of its own.
- **The block stack is a fixed 256 entries** and overflow is a hard exit.
- **A value held across the generation of another operand breaks a split
  method if that operand holds a seam.** A second half enters after the seam,
  so a value generated before it, in a block no path reaches there, does not
  dominate its use: `--verify` says so. Every site that evaluates operands in
  turn and uses the earlier ones afterwards goes through `genlExprsAcross`,
  which keeps each in flight across a seam ("A split method"); an address held
  that way cannot be, so it is taken after the seam, as a place written to the
  left of an `await` is, or its `await` is refused before generation
  (`awaitWalk`). A new such site needs one or the other, in the same order flow
  walks it.
- **A message seam is laid out before it is reached**, by its envelope, the
  last argument of the call it awaits ("A message's reply"). Anything that
  makes a temporary, or puts a value in flight, between that argument and the
  seam -- a call awaited whose result were itself a temporary, say -- makes
  the record laid out differ from the one the seam builds, which `genlAwait`
  refuses as unreachable rather than build a wrong record.
- **A jump out of the middle of a statement finalizes its pending temporaries
  before the locals of the blocks it leaves**, whatever order they were made
  in: `f(mk(1).n, { let x = mk(2); if c { return; } 3 })` finalizes the first
  `mk` before `x`. Each dies once; only the order, in that shape, is not
  newest first.
- **A function taking an aggregate passed as a pointer or a slice, or returning any
  aggregate but one or two scalars, is a different LLVM function after
  `genlAggCopies`** (section 6, "Large aggregates", "Lending a place to a
  call"): remade with pointer parameters or another result type and the old
  one deleted, so a `FnDclNode`'s `llvmvar`, or any other function value
  kept from generation, is stale once it has run.
  Nothing after it reads one.

## 9. Code pointer map

| File | Function | Purpose |
| --- | --- | --- |
| `conec.c` | `main` | calls `genSetup` **before** parsing, for target pointer size |
| `genllvm/genllvm.c` | `genSetup`, `genClose` | target machine, data layout, context, `%void`; LLVM's pretty stack trace, for a crash inside LLVM |
| | `genlLLVMOptions` | the LLVM options `CONE_LLVM_OPTIONS` names, and a GPU target's own (the flat address space; machine CSE, loop strength reduction and CodeGenPrepare off), parsed before the context exists; a compile and the ThinLTO link both call it |
| | `genlCheckBlockEnds` | every block of every defined function ends in its one terminator, else a compiler defect reported per block (section 6) |
| | `genpgm` | generate, settle the blocks no path reaches and check every block's terminator, move large aggregates into memory (not on a GPU target), verify, dump, optimize (release: LLVM's `default<O2>` for the target machine; a GPU target's pipeline inlines, breaks up aggregates and infers address spaces, then the kernels are settled, then the control flow is structured, at every level), emit; nothing past generation once it reported an error, nor once a kernel's slice was refused |
| | `genlGpuCalls`, `genlCallWalk`, `genlRecursion` | on a GPU target, every defined function but a kernel marked `alwaysinline`, and a cycle of calls refused (section 7) |
| | `genlGpuAggregates`, `genlGpuAggregatesFn`, `genlAggLeaves` | on a GPU target, after optimization, each struct or array value carried as its scalar leaves (section 7) |
| | `genlGpuRetypeFn`, `genlGpuPointee` | on a GPU target, after optimization, a first field's address computed from its struct's type again (for a load, a store, an address computation or an atomic), and an array's from its first element's (section 7) |
| | `genlGpuGepChainsFn` | on a GPU target, after optimization, an address computed from another in one step, or beside it (section 7) |
| | `genlProgram` | create the module with the target's triple and data layout, the two-pass symbols-then-implementations walk, then the entry and the stitched pair |
| | `genlIsEntryMain`, `genlEntry` | the program's own `main` (renamed `cone.main`), and the C `main` built round it: stitched init, `cone.main` (or, for a `main` returning a Result, the `-mainresult` that calls it and prints its failure), stitched final, its result the exit status |
| | `genlStitchFn`, `genlStitch` | the program's stitched init and final: declared by the entry or on the first call to `initAll()` or `finalAll()`, built last, every module's `init` in the module order and every finalizer in the reverse, each guarded by the `cone.live` flag |
| | `genlInitByCtor`, `genlCtors` | a C-named module's `init` as a static constructor: `cone.ctor`, calling each such module this object generates in the module order, registered in `llvm.global_ctors` at priority 1000; the stitched init leaves those out |
| | `genlGlobalSyms`, `genlGlobalImpl` | declare a node's symbol; emit its body |
| | `genlImportedInstances` | emit the bodies of the instances this compile made of a module it does not generate |
| | `genlFn`, `genlParmVar`, `genlAlloca` | function body (a split method's first half, then its second halves), parameter allocas, entry-block alloca placement |
| | `genlParmInPlace` | whether a parameter passed as a pointer is only read, its store marked for the pass to read it in place (section 6, "Lending a place to a call") |
| | `genlRootNote`, `genlRootBirth`, `genlRootFrame`, `genlRootsSave`, `genlRootsRestore` | roots: a slot noted as one, a birth's slot, the frame's map, push and pops; the roots set aside around a nested function |
| | `genlGloFnName`, `genlGloVarName` | declare a function or global under the symbol `nameSymbol` spells |
| | `genlIsVoidMain` | whether a function is a `main` returning nothing, generated returning `i32 0` for the exit status |
| | `genlClaimSymbol`, `genlSymAgree`, `genlSymOwner` | one symbol, one global: which of two declarations spelling one symbol has it, or `ErrorCNameConflict` / `ErrorCNameDefTwice` |
| | `genlGloVarIsConstant` | whether a `let` global is an LLVM constant: an initial value, not `extern`, no drop function |
| | `genlLinkage`, `genlDefinition`, `genlIsDefinedHere`, `genlVtableDefinition` | linkage, storage class and calling convention, together, from the declaration facts and what this object does with the symbol: declares it, defines it, defines and exports it, or defines it shared |
| | `genlComdat`, `genlNameAnonFn` | the per-definition COMDAT that lets the linker drop a symbol, its kind read off the linkage; the private name an anonymous `fn` needs to have one |
| | `genlComdatSupport` | what the target's object format does with COMDATs |
| | `genlOut` | emit object and asm, the asm from a copy of the module, by a target machine of its own, on a GPU target |
| `ir/export.c` | `dclIsInstance` | whether a declaration is a generic's instance or a member of one — every function and global of a generic module's instance among them |
| | `dclIsExported`, `typeHoldsExpanded` | whether a library compile exports a definition to its importers; the include-file generator asks the same |
| `genllvm/genltype.c` | `genlType`, `_genlType` | the memoizing entry, which generates the queued pointees, then the queued vtables' globals, once the outermost type is done, and the per-tag lowering switch |
| | `genlUsize` | `usize`'s LLVM type: `ConeOptions.ptrsize` bits, the target's pointer, but 32 on SPIR-V's Vulkan form (section 7) |
| | `genlPointee`, `genlPointeeType` | the Cone type a reference, pointer or slice points at, and its LLVM type: what every load, GEP and call through it is typed by |
| | `genlVtableSlotFnType` | a vtable slot's function type, self erased to `*u8`: the slot's type, a thunk's, and a virtual call's |
| | `genlSetupTaggedTrait`, `genlSameSizeTrait` | the three enum shapes |
| | `genlVtable`, `genlVtableImpls`, `genlVtableImpl` | vtable type and the virtref fat pointer; then, once no type is being generated, the per-struct constants (the implementer's type record last) and their list |
| | `genlVtableThunk` | the function filling a slot a folded method satisfies: shift the receiver along the recorded field path, tail-call the method |
| | `genlVtableInlineFn` | the function filling a slot an `inline` method satisfies: the method's expansion over the slot's parameters (an inline method has no symbol; only an enum's has a slot, `structMakeVtable`) |
| `genllvm/genlgpu.c` | `genlComputeEntry`, `genlGpuInvocation`, `genlGpuHandle`, `genlGpuArrayLength` | a compute entry point's kernel: its parameters from the bindings and the built-ins, each buffer's count by a call `genlGpuPatch` rewrites (section 7, "Compute entry points") |
| | `genlGpuFailCheck`, `genlGpuPanic`, `genlIsConePanic` | on a GPU target, a failed check and core's `panic` as a call to `cone.gpu.fail` |
| | `genlGpuMath` | on a GPU target, a call to the C library's math by its C symbol as the LLVM intrinsic, GLSL.std.450's instruction (section 7, "The C library's math") |
| | `genlGpuEntries`, `genlGpuRecord`, `genlGpuFileId`, `genlGpuOneReturn` | each kernel settled once everything is inlined: a failure recorded in its error buffer and the kernel left, its returns made one |
| | `genlGpuSlices`, `genlGpuFold`, `genlGpuPartOf`, `genlGpuSite` | each step by pointer arithmetic folded into an access chain of a buffer or fixed array, or refused (`ErrorGpuSliceOrigin`) where the node it was made for is |
| | `genlGpuSignedRem` | on a GPU target, after optimization, each `srem` made the dividend less the quotient times the divisor (section 7) |
| | `genlGpuBufferAccess` | a struct or array loaded from or stored into a storage buffer a scalar at a time |
| | `genlGpuOut`, `genlGpuPatch` | the Vulkan form's module emitted to memory, `OpArrayLength` and the source files' list written into it |
| | `genlGpuNoContraction`, `genlGpuNoContractionAsm` | every float operation's result but a remainder's decorated `NoContraction`, in the module and in `--asm`'s text (section 7, "The C library's math") |
| | `genlGpuFloatPreserve`, `genlGpuFloatPreserveAsm` | `SignedZeroInfNanPreserve` declared on every entry point of a module with floats, in the module and in `--asm`'s text (section 7, "IEEE comparisons in a kernel") |
| `genllvm/genlgpusync.c` | `genlGpuAtomics`, `genlGpuAtomicConstPtr`, `genlGpuCompareSwap`, `genlGpuAtomicSite` | on a GPU target, after optimization, each atomic's scope and ordering from its memory, an atomic at a constant place reached by an address-computing instruction, a compareSwap as `llvm.spv.cmpxchg`, one on unshared memory refused in a kernel (`ErrorGpuAtomicPlace`) (section 7, "What invocations share") |
| | `genlGpuBarrier`, `genlGpuGlobalSpace` | the two barriers as LLVM's SPIR-V intrinsics; a `@workgroup` global's address space |
| | `genlCpuBarrier` | a barrier on a native target: the thread's barrier hook called when it is set (section 7, "Barriers on the CPU") |
| | `genlGpuSyncPatch` | the emitted module put right: a relaxed atomic's semantics None, a compare-and-swap's result rid of the insertions the backend writes after it |
| `genllvm/genlcabi.c` | `genlCAbiTarget`, `genlIsCAbiFn`, `genlCAbiPlan`, `genlCAbiPassOne`, `genlCAbiArm64Apple`, `genlCAbiHomog` | which C ABI the target follows, which functions cross by it, and how each value of a signature crosses (direct, coerced to one or two scalars, through a pointer, `byval`) |
| | `genlCAbiWalk`, `genlCAbiClassify`, `genlCAbiEightbyte` | SysV x86-64's classification of a struct of up to 16 bytes: its scalars, the class of each eightbyte, the scalar each crosses as |
| | `genlCAbiExtend`, `genlCAbiMark` | the `zeroext` or `signext` a narrow integer crosses with, and the `sret` and `byval` marks, put on a declaration or a call |
| | `genlFnDclType`, `genlCAbiFnType`, `genlCAbiDeclare`, `genlFnDclCall`, `genlFnPtrCall`, `genlFnDclParm`, `genlFnDclReturn` | a declared function's LLVM type (and a `ccall` signature's), its marks (and the `"cone-cabi"` mark `genlAggCopies` leaves alone), a direct call to it and a call through a reference to it, its prologue's parameters and its returns — lowered for a C-named one |
| `genllvm/genllvm.c` | `genlBorrowKind`, `genlBorrowAttrs`, `genlRunsDeaths`, `genlBorrowDeref` | which borrowed parameters get `noalias` (a `&uni`, an `&imm` holding no atomic; not the `self` of a `final` or a drop), marked at the symbol and, for `dereferenceable`, with the body (section 6, "noalias on a borrowed parameter") |
| `genllvm/genlvector.c` | `genlVectorIntrinsic`, `genlDivideCheck`, `genlVectorShift` | a vector's operator, math or reduction, over its first argument's lanes; the one check before an integer division; a shift defined past the width (section 3, "Vectors") |
| | `genlVectorConvert`, `genlVectorLanes`, `genlVectorArray`, `genlVectorLane` | a vector's conversion, construction and select (a type literal); a lane type as another over whole vectors; an array as a vector and back; the address of a lane, bounds checked |
| `genllvm/genlaggcopy.c` | `genlAggCopies`, `genlAggFn`, `genlAggRetClass` | once the module is generated, every struct, array or tuple of more than `GenlAggCopyMin` bytes moved into memory, function by function, and every smaller aggregate result returned as a vector, as integers or through a slot (section 6, "Large aggregates") |
| | `genlAggRetype`, `genlAggSig`, `genlAggCall` | a function taking or returning one remade with pointer parameters and a result slot first; each call to that type passing homes |
| | `genlAggInst`, `genlAggHomeOf`, `genlAggReadInPlace` | each instruction making or taking one, rewritten to copy between homes; a value's home, made where it is; a load read where it lies when nothing between could change it |
| | `genlAggCopyTo`, `genlAggConstTo`, `genlAggPhis`, `genlAggEdge` | a copy with `llvm.memcpy`, a constant's with `llvm.memset` or field by field, each phi's slot filled at its predecessors' ends, an edge given a block of its own |
| | `genlAggByPtr`, `genlAggPassesByPtr` | whether an argument of an LLVM type is passed as a pointer (section 6, "Lending a place to a call") |
| | `genlAggLent`, `genlAggArgPtr`, `genlAggWideStore` | a load generation lent, passed its address; any other argument passed as a pointer, copied: where it was loaded, a call's result slot passed on, or stored wide |
| | `genlAggIsSlice`, `genlAggParmJoin` | a literal `{ ptr, count }` struct, passed as its two scalars; the parameter's value rebuilt as the body begins (section 6, "noalias on a borrowed parameter") |
| | `genlAggParmInPlace`, `genlAggParmLoad` | a parameter only read, its variable's slot made the pointer; any other read whole as the body begins |
| `genllvm/genlstmt.c` | `genlBlock` | block creation, phi state; no statement, release or back edge once the path ended; each statement's temporaries finalized at its end |
| | `genlBreak`, `genlReturn` | phi edges, temporaries and dealias; inlined-return-as-break; the path ended after |
| | `genlDropZeroAccesses` | once the module is made, every load and store of a zero-size value deleted (section 6, "Zero-size values") |
| | `genlEndPath`, `genlPathEnded`, `genlSettleUnreached` | after a jump, generation goes on in a block no path reaches; whether it is there; each such block deleted or ended by `unreachable` once the module is made (section 6, "A jump ends the path") |
| `genllvm/genlexpr.c` | `genlExpr`, `genlAddr`, `genlStore` | the value / address / store trio — section 4 |
| | `genlFlatAddr`, `genlVarSym` | a global's address as a reference holds it: cast to the flat address space on a GPU target (section 7) |
| | `genlTerm`, `genlIsBirth`, `genlAddrThroughRef`, `genlExprForLocal` | an expression's value, and whether it is a birth to root (section 3, "Roots") |
| | `genlStoreBarrier` | after a store through a reference or pointer, the barrier on what was stored (section 3, "The write barrier") |
| | `genlAddrType` | the Cone type of what `genlAddr`'s address points at |
| | `genlFnCallInternal` | indirect calls, virtual dispatch, generator-level inlining, the intrinsic switch |
| | `genlDeclaredIntrinsic` | the LLVM implementation of each intrinsic declared in core, by kind and Cone type |
| | `genlBitIntrinsic` | an integer's bit intrinsics and the integer methods built from them: counts, rotates, masked shifts |
| | `genlShift` | `<<` and `>>` on an integer, defined past the width: a compare and a select, none for a constant amount |
| | `genlAtomicIntrinsic` | an atomic intrinsic, reached from `genlFnCall` with the call's constant orderings |
| | `genlLendable`, `genlLendQuiet`, `genlCallLends`, `genlArgsLending` | whether a call may be handed an argument's own storage, each case written out; a call keeping Cone's convention; its arguments, each lent place loaded from its address and marked (section 6, "Lending a place to a call") |
| | `genlConvert`, `genlRecast`, `genlIsType` | the three cast forms |
| | `genlArrayIndex`, `genlBoundsCheck` | multi-dimensional GEP and its checks |
| | `genlArrayLitInto`, `genlArrayRun` | an array's contents repeating a value, or the scalars of one written with several sizes, filled in place element by element, into a variable or an allocation: a `memset` for a null constant, a loop for any other repeated value, never one aggregate ([literals](../nodes/literals.md), "Generation") |
| | `genlArrayLitScalars`, `genlArrayConstRows` | a literal of scalars wanted as a value: the nested constant, rows cut from the scalars, or filled into a local and loaded |
| | `genlSubslice` | a borrowed range index, `&x[a..<b]`: the slice `{&x[a], b - a}` once `a <= b <= count` is checked |
| `genllvm/genlalloc.c` | `genlRefTypeSetup`, `genlallocref` | the `{region, perm, value}` header and an allocation's emission, in its order (section 3) |
| | `genlRegionHeader`, `genlRegionAlias`, `genlRegionDealias`, `genlRegionDeath` | the header a region method is handed; calling `aliasRef`, `dealiasRef` and `free` at each reference event; a death in place, then `free` |
| | `genlOwnerHeader`, `genlVirtHeader`, `genlVirtRecord`, `genlVirtFinalize` | an owning virtual reference's header, from its vtable record's alignment; that record; its value's death through the record's `finalize` |
| | `genlHollowRelease`, `genlRegionDealiasPart`, `genlHollowDeath`, `genlReleasePart` | a hollowed variable's release: the death of a value moved out, or an element of it, finalizing none of it and freeing the memory |
| | `genlReleaseOwning`, `genlDealiasNodes` | releasing one owner of an owning reference or of each a tuple value carries, and replaying flow's lists |
| | `genlTempKeep`, `genlTempsEnd`, `genlTempsJump`, `genlTempRelease` | a temporary kept in its slot; those a part made finalized at its end, or before a jump ("Temporaries"); a lock's guard in a split method only where its flag says it holds its lock ("A split method") |
| `genllvm/genlawait.c` | `genlAwait`, `genlSeamLayout`, `genlSeamGiveBack`, `genlSeamRecord` | a seam of a split method: what is awaited, the record laid out (once) and its second half and resume function declared, the locks given back, the record built and parked, the return; what follows in a `resume` block ("A split method") |
| `genllvm/genlyield.c` | `genlGenBegin`, `genlGenEnd`, `genlYield`, `genlGenReturn` | a generator's `next` ("A generator"): the frame found and the first call's boxes made at the entry, the entry switch on the state, a `yield`'s state store, return and resume stub, the done block, a return's `GenDone` |
| | `genlGenPlan`, `genlGenFrameType`, `genlGenFrameVar`, `genlGenFrameFlag`, `genlGenSelfHolding`, `genlGenDrop` | the frame: which locals, in what kind of storage, its LLVM type after the struct's fields, a local's storage and drop flag found there, the generator's death |
| | `genlSplitHalves`, `genlSplitHalf`, `genlSeamEntry` | each second half: the method generated again, its entry moving the record's values back and branching to the seam's `resume` block |
| | `genlAwaitReply`, `genlSeamReply`, `genlSeamResume` | a message seam's envelope, the seam laid out and its record's slot reserved where it is passed (an operation's seam makes its envelope at the seam and starts the operation with it); the seam's resume function, which takes the record out of the pending table, calls the second half and answers ("A message's reply") |
| | `genlSeamDrop` | a parked record's drop function, which its pending table calls if the actor dies with it parked ("A message's reply", "An abandoned record") |
| | `genlSeamTrace` | a parked record's trace function, which its actor's collector reaches through the pending table ("A traced record") |
| | `genlAwaitFuture`, `genlFutureOpen` | a seam awaiting a future: gone on from where it stands when the future has its ending, else parked on it; the value opened out of the future on either path and in the resume function ("A message's reply", "A future") |
| | `genlExprsAcross`, `genlHasSeam` | operands in order (`awaitOrder`'s, where a seam cuts them), each made before a later one's seam kept in flight across it (`GenFlight`), a receiver or a borrow of a plain path made after it |
| | `genlKeepAcross`, `genlKeptAcross` | one value kept in flight across a seam to come, and read back after it: an assignment's value while its place, holding the seam, is reached |
| | `genlPlacePre`, `genlPlacePreEnd`, `genlPreOf`, `genlNeedsPre` | the indexes of places holding a seam in an index made first, in the order written (`awaitChainLevels`), and noted for `genlAddr` and `genlSubslice` to take: a place indexed more than once, both sides of a swap, a slice's bounds, a parallel assignment's places |
| | `genlHeldBegin`, `genlHeldIf` | a temporary lock guard's flag, and code run while it holds its lock |
| `genllvm/genllto.cpp` | `genlWriteThinBitcode`, `genlThinLink` | link-time optimisation (section 7, "Link-time optimisation"): a module's bitcode with its ThinLTO summary and hash; the whole-program ThinLTO pass over every module, with the kept symbols, section splitting and cache (the `--lto` compile in `genllvm.c`, and `genlLtoLink`, the `--lto-link` entry) |
| `genllvm/genlpar.c` | `genlParallelRun`, `genlParCapture`, `genlParCount` | a parallel each: the index and loop generated as a function of their own, a variable of the caller's found through the function's record, the call of `actors.parallelEach`, a number range's count ("A parallel each") |
| | `genlFinalizeAt`, `genlCallDrop`, `genlEachElem` | a value's death in place, whatever its type: a local's, a field's, a region value's before its `free`, and the `finalize` intrinsic |
| | `genlTypeDrop`, `genlStructDrop`, `genlEnumDrop` | the body of a drop the compiler gave a type: a struct's `final` calls, its fields' deaths, its owners' release; an enum's tag dispatching to its variant's |
| | `genlAliasHeld` | a copied struct, enum, tuple or array: `aliasRef` on each counted reference its death releases |
| | `genlTypeRecord`, `genlTypeRecordOf`, `genlTypeRecFn`, `genlTypeRecNothing` | a type's record, once per object: its size, alignment, finalizer function, trace function and flags; what an `alloc` that asks is handed, `mem.typeRecord`, and a root map's entries |
| | `genlTraceAt`, `genlTraceWalk`, `genlTraceRef`, `genlTraceVariants` | a value's traced references, each handed to its region's `mark`: a record's trace, and `mem.trace` |
| | `genlBarrierAt`, `itypeHoldsBarriered` | the write barrier: the same walk over a value just stored, each reference into a region with a `writeBarrier` handed to it |
| `packages/conestd/roots.cone` | `cone_gcframes`, `cone_traceRoots` | the head of the chain of frames, and its walk, which `mem.traceRoots` calls |
| `packages/conestd/barrier.cone` | `cone_barrierHook`, `cone_barrierCtx`, `cone_setBarrierHook`, `cone_clearBarrierHook` | the thread's barrier hook and its context, which a barrier on the CPU calls, and core's `setBarrierHook` and `clearBarrierHook` |
| `packages/conestd/rawblocks.cone` | `cone_rawBlockAlloc`, `cone_rawBlockResize`, `cone_rawBlockRelease` | the raw blocks layer, `libc`'s `malloc`, `realloc` and `free` and nothing more: core's `RawBlocks`, which the regions of `Uni`, `Rc` and `Arc`, the heap region (`heapregion.c`), the collections' `freeze`, an arena's blocks and an actor's chunks go through |
| `packages/conestd/hash.cone` | `cone_hashSeed` | the process's hash seed, 64 random bits from the OS (the C runtime's `rand_s` on Windows, `getentropy` elsewhere) drawn once, the first time core's `processSeed` asks, from any thread: what `Hasher.seeded()` starts from |
| `packages/conestd/cnames.c` | `cone_stdin`, `cone_stdout`, `cone_stderr`, `cone_errno`, `cone_time`, `cone_timespec_get`; the globals `EILSEQ`, `LC_ALL`, `LC_COLLATE`, `LC_CTYPE`, `LC_MONETARY`, `LC_NUMERIC`, `LC_TIME` | the C library's names that differ by platform or that Cone cannot spell, each answered from the C library's own header, which `libc`'s `stdin()`, `stdout()`, `stderr()`, `errno()`, `time`, `timespec_get`, `EILSEQ` and the locale categories bind (`libc` is C-named, with no prelude and so no `isWindows()`, so a number that differs by C library is a global read as a constant is) |
| `packages/conestd/floatfmt.cone` | `cone_floatShortest`, `cone_floatShortest32` | a float as the shortest text that reads back as the same float (Ryu's digits), written as Python's `repr` writes it: core's `FloatText`, and so the text of every f64 and f32 a `TextOut` writes; an infinity as `inf` and every NaN as `nan`; the same text on every OS; `cone_floatDigits`, `cone_floatDigits32` give the same digits as an integer and a power of ten (core's `FloatText.shortest`, which json lays out itself) |
| `packages/conestd/stdio.cone` | `consoleDeliver`, `cone_consoleInstall`, `printStr` and the other `print` and `eprint` functions, `cone_textGrow`, `cone_textFinish`, `cone_stdinChunk` | standard input's buffer (one block, made on the first read that needs it, under the stdin lock; the `stdinput` package's `readLine`, `readAll` and `readBytes` read through it) and the console: a send statement's record handed over whole, under the console's lock, and written at once to a terminal and to standard error, or held in the console's own buffer for a file or a pipe until it fills, standard error writes, a flush or the program's end; three slots (`consoleEngine`, `consoleEngineBytes`, `consoleEngineControl`) for an engine that takes records, lone texts and flush instead, installed under the console's lock by `cone_consoleInstall` (the actors package's console owner, `packages/actors/src/console.cone`). Also the slow side of core's `TextOut` (making room for a record, the writer's death) |
| `packages/conestd/console.c` | `cone_consoleLock`, `cone_consoleIsTty`, `cone_consoleWrite`, `cone_consoleWriteParts`, `cone_consoleAtExit`, `cone_stdinLock`, `cone_stdinRead` | the console's operating-system calls: an SRWLOCK or a pthread mutex, the terminal test, a write that carries on until every byte is out (`_write`, `write`), a gathered write (`writev` on POSIX; Windows has none for a console or a pipe, so the parts go out one after another under the lock), and `atexit`; and standard input's raw read under a lock of its own, never the console's (Windows: `ReadConsoleW` converted to UTF-8 on a console, with a leftover and a held high surrogate, else `ReadFile` on the handle, which the C runtime's text mode never sees; POSIX: `read(0)` again after EINTR) |
| `packages/conestd/oscalls.c` | `cone_futexWait`, `cone_futexWake`, `cone_threadId`, `cone_processors`, `cone_flushProcessWriteBuffers` | Linux's system calls the `sync` and `thread` packages need and Cone cannot call (the futex is one variadic `syscall`), empty on Windows, whose kernel32 those packages bind directly: the futex's wait and wake on a 32-bit word, the kernel's thread id, the online processors, and the process-wide memory barrier (`membarrier`, or a protection change on a dirty page when the kernel refuses it); the packages choose by `isWindows()`, and POSIX's `pthread_create`, `sched_yield` and `nanosleep` they bind by name |
| `ir/types/reference.h` | `enum ManagedRefFields` | `RegionField`, `PermField`, `ValueField` |
| `ir/name.c` | `nameSymbol`, `nameType`, `nameVtable`, `nameVtableImpl`, `nameVtableList` | spelling a symbol from a node's owner chain and facts, and a type argument within it — the rules are in [Names and Namespaces](../../../../doc/design/names-and-namespaces.md), "Symbols" |
| `ir/dclinfo.c` | `dclInfoJoin` | writes the declaration facts where a declaration joins its namespace |

## 10. What lives elsewhere

| Question | Note |
| --- | --- |
| What a region and a permission mean before they are erased | [References and Regions](../../../../doc/design/references-and-regions.md) |
| What injected the reference-count nodes and dealias lists | [Flow Analysis](flow.md) |
| What guarantees every node has a `vtype` | [IR Nodes](../nodes/_index.md), "--checktree" |
