An **intrinsic** is a function whose value is an `IntrinsicNode` in place of a
body: the compiler supplies what it does, and generation expands it at each call
rather than calling anything (`genlFnCallInternal`). There are two kinds, and
they differ in who declares them and in how their meaning is decided.

| | Built in C | Declared in Cone with `@intrinsic` |
| --- | --- | --- |
| Declared by | `corenumber.c`, `corelib.c`, `struct.c` (an enum's `==`) | `packages/core/src/core.cone`, as functions of the opaque struct `mem` |
| Named | as a method or operator of a type | through `mem`: `mem.sizeof[T]()` |
| Kinds | `NegIntrinsic` … `FinalAllIntrinsic` | `SizeofIntrinsic` … `ClampIntrinsic` (`FirstDeclaredIntrinsic` onward) |
| Meaning decided | at generation, by the LLVM type kind of argument 0 | by the registry, in Cone terms; the Cone type rides on the node (`typearg`) |
| Reference page | none: the number and pointer methods | `doc/manual/safe-intrinsics.html` |

The kinds built in C are left as they are until the number types are rebuilt
over generics; nothing new is to be added to them. The one exception is the
`Vec*` kinds (`VecSum` … `VecAll`, with `VecLoad`, `VecStore`, `VecGather` and `VecScatter`, which take a slice), built in C because `Vector` has no Cone
declaration to hang a declared intrinsic on (`vector.md`). **A new intrinsic is declared
in core, entered in the registry, and given an arm in `genlDeclaredIntrinsic`**
— or, for one whose meaning depends on its call as well as its instance, as the
atomic operations' orderings do, in `genlAtomicIntrinsic`, which `genlFnCall`
reaches with the call's own arguments.

**An integer's bit intrinsics are also its methods.** `countOnes`,
`leadingZeros`, `trailingZeros`, `rotateLeft`, `rotateRight`, `shlMasked` and
`shrMasked` are declared in core's `mem` like the rest, and `corenumber.c`
(`nbrBitMethods`) also gives every integer type a method of each name whose
`IntrinsicNode` is the same declared kind, its `typearg` the type itself: the
instance the generic declaration would have for that type. So `x.leadingZeros()`
and `mem.leadingZeros(x)` are one registry entry and one arm of
`genlDeclaredIntrinsic`, and the meaning is still decided by the Cone type,
never by an LLVM type kind. The methods are built in C only because Cone source
cannot yet add a method to a number type; they keep the lowering under
`--intrinsic-fallback`, which is what lets `intrinsic_bits` check each fallback
body against it in one run.

**A number's `abs`, `min`, `max`, `clamp`, `floor`, `ceil`, `round` and `fma` are declared the
same way and are methods the same way.** They are in core's `mem`, in the registry (with
classes `ClassSigned | ClassFloat` for `abs`, `ClassInt | ClassFloat` for `min`, `max` and
`clamp`, `ClassFloat` for the rest) and have one arm each in `genlDeclaredIntrinsic`,
which all go to `genlNumberIntrinsic`. `nbrMathMethods` (`corenumber.c`) gives every
number type the ones that apply to it (no `abs` on an unsigned integer, no rounding or
`fma` on an integer), the node's `typearg` the type; `vectorMethods` (`vector.c`,
`vecAddLanewise`) gives a vector the same kinds with the *vector type* as the `typearg`.
So one lowering serves a scalar and a vector: `genlNumberIntrinsic` reads the lane type
from the Cone type (the element type of a vector, else the type itself), and LLVM's
`llvm.fabs`, `llvm.abs`, `llvm.minimum`, `llvm.smin`, `llvm.floor`, `llvm.fma` and the
rest are overloaded on a whole vector as on a number. This is the house rule kept: the
meaning is the Cone type's, never an LLVM type kind. They carry no fallback body (the
registry's `fallback` is 0), so `--intrinsic-fallback` changes nothing for them. A
type outside the class is refused for `mem.abs[T]` and the rest by `intrinsicClassCheck`
as for the bit operations; a method asked of a type that lacks it is `ErrorNoMbr`.

**A float's `trunc`, `copysign`, `tan`, `asin`, `acos`, `atan`, `atan2`, `exp`, `exp2`, `ln`, `log2`, `log10`, `pow`,
`powi`, `hypot`, `cbrt`, `sinh`, `cosh`, `tanh`, `isNaN`, `isInfinite` and `isFinite` are methods
of the float types alone, declared in C and not in core.** `nbrMathMethods` (`corenumber.c`) adds
them to `f32` and `f64` after the shared ones, kinds `TanIntrinsic` to `IsFiniteIntrinsic`, each
node's `typearg` the float type, and they go through `genlDeclaredIntrinsic` to
`genlNumberIntrinsic` (they are not in the registry, there being no `mem.tan`; a vector does not
have them). Each is LLVM's overloaded intrinsic of the same meaning (`llvm.tan`, `llvm.atan2`,
`llvm.log` for `ln`, `llvm.pow`, `llvm.sinh` and the rest) on a GPU and on WebAssembly; on a CPU target
each is instead a call to conestd's own `cone_<name>` / `cone_<name>f` (`genlConeMathName`, see
"Cone's own math" in generation.md), and the rest of this paragraph is the GPU/wasm form, except: `powi` is `llvm.powi` (on a
GPU, `pow` of the magnitude, negated for a negative base and an odd exponent, and 1 for an
exponent of 0, because GLSL's `pow` is undefined for a negative base); `copysign` is
`llvm.copysign` (on a GPU, an and of each value's bits and an or of the two, because the SPIR-V
back end cannot select it); `hypot` and `cbrt` have no intrinsic, so
they call the C library by name (`genlCallLibm`; an `f32`'s `hypot` through the double form,
the UCRT having no `hypotf`), and on a GPU are `sqrt(fma(x, x, y*y))` and the sign of `x` times
`exp2(log2|x| / 3)`; `isNaN` is `fcmp une x, x`, `isInfinite` and `isFinite` compare `llvm.fabs`
with the infinity, and on a GPU all three are integer comparisons of the bits below the sign with
the infinity's (above it, equal to it, below it: `genlGpuFloatClass`), because a Vulkan driver may
assume a float operation sees no NaN or infinity unless the module declares
`SignedZeroInfNanPreserve`, which Cone declares for the comparisons' sake
([generation](../phases/generation.md), "IEEE comparisons in a kernel"); the bit tests do not
depend on the mode. The GPU's math table (`genlGpuMath`) is for C
bindings and is untouched: these methods reach the GPU as intrinsics, not by C symbol.

**A bool's `&&` and `||` are methods with no function behind them.** `newNbrTypeNode`
(`corenumber.c`) declares both on `bool` alone, valued `LogicAndIntrinsic` and
`LogicOrIntrinsic` (kinds built in C, below `FirstDeclaredIntrinsic`). They are never
generated and never called: `fnCallLogicMethod` finds them on the left operand's type and
leaves the `LogicNode` as it is, whose code the operators have always been, so narrowing,
folding and generation do not change. They exist so that the operators are methods of the
left operand's type for every type, bool's included. ⚑ They move to the library, as macros
like Option's and Result's, when the number types' operators do.

**An integer's and bool's `hash` is a method with no function behind it.**
`nbrAddHashMethods` (`corenumber.c`), called when name resolution reaches core's
`Hasher`, gives `bool` and every integer type `hash(self, h &uni Hasher)`, the
method core's `Hash` trait requires, whose value is a `HashNbrIntrinsic` node
(a kind built in C, below `FirstDeclaredIntrinsic`). It is never generated: type
check, once the method is selected (`fnCallLowerMethod`), rewrites the call to
the Hasher's own `writeU64` of the value converted to a `u64`
(`fnCallHashNumber`). It exists so that `key.hash(h)` in a generic function
reaches something for a `K` that is a number; the grant that makes `u32 is Hash`
true is in `genericTypeIs` ([generic](generic.md), "Constraints").

**A number's, bool's and char's 	oText is a method with no function behind it,
too.** 
brAddTextMethods (corenumber.c), called when name resolution reaches
core's TextOut, gives ool, char and every number type
	oText(self, out &uni TextOut), whose value is a TextNbrIntrinsic node. It is
never generated: type check, once the method is selected, rewrites the call to the
TextOut method that writes that kind of value, putI64 or putU64 of the value
converted, putF64, putF32, putBool or putChar (nCallTextNumber; a borrow
of the number is read through first). It exists so that x.toText(out), which the
compiler writes for every value sent as text (	extSendFallback, contents.c) and
which a generic function or a type's own 	oText may write, reaches something for
a number.

*Provenance: read from source and measured, September 2026.*

## Principles — [derived]

**The registry is the definition of record, and it speaks Cone.** Each entry in
`intrinsicRegistry` (`ir/stmt/intrinsic.c`) is a name, its signature as shapes
over the one type parameter `T` (or over none: `traceRoots`, `srcFile`,
`srcLine` are the entries without it, and their instances carry no `typearg`), whether a call can break memory safety (and so
belongs in `trust`), whether a Cone fallback body may be written, the phase that
answers it, whether this back end lowers it itself, and the class of types `T`
may be where that is narrower than every type with a size (`IntrinsicClass`: the
atomic operations take an integer of 8 to 64 bits, `bool` or a raw pointer, or
part of that, an integer's bit operations an integer, and a number's math a float,
a signed integer or an integer as each says). No LLVM name appears in
it. ▸ **Forbids** passing an LLVM intrinsic name through (`@intrinsic("llvm.…")`)
and deciding a new intrinsic's meaning from an LLVM type: the LLVM instructions
in `genlDeclaredIntrinsic` are one implementation of the entry, which a native
generator would implement again from the same entry and the reference page
[Jon 26 Sep: "capabilities we would be proud to build in the native code
generator"].

**An intrinsic never has a symbol.** Its lowering is expanded at the call, and so
is its fallback body, which is compiled as an inline function. ▸ **Settles**
`fnDclIsExpanded` (true for `DclIntrinsic`, so the include file keeps the
declaration whole), the refusal of `extern` and `@c` beside `@intrinsic`, and the
refusal of a borrowed reference to one (`ErrorInlineRef`).

**Core folds one name into every module for them, not one per intrinsic.** The
core package is every module's prelude, and its public names are folded into
each module, where a module may not declare the same name (`ErrorDupName`). So
core declares the intrinsics inside one public name, `mem`, and a module may
declare its own `finalize` or `sizeof`. `mem` is meant to be a submodule,
`core.mem`, and is a struct today only because a submodule of core cannot be
reached (below, Hazards); the path a call writes, `mem.sizeof[T]()`, is the one
a submodule would give, so moving it changes no call.

**A fallback body must mean what the entry means.** It is what a back end with no
lowering runs, and `--intrinsic-fallback` runs it in place of the lowering, so
the two are tested against each other by running one scenario both ways
(`intrinsic_success`, `intrinsic_atomic`). An entry nothing in Cone can express (`sizeof`,
`finalize`, `writeRaw`) refuses a body. An atomic operation's body is the plain
operation, which means what the entry means for one thread, all a back end with
no atomic instructions can run.

**What is refused is refused both ways.** A type outside an entry's class and an
atomic ordering that is not a constant, or is one the operation forbids, are
judged whether the call is lowered or runs its fallback body: the class on the
instance before its body is checked (`intrinsicClassCheck`), so a fallback body
is never type checked at a type it was not written for, and the orderings at the
call (`intrinsicCallCheck`), since an instance is shared by every call at its
type while each call gives its own orderings.

## The life of a declared intrinsic

1. **Parse** (`parseFn`). `@intrinsic` after `fn`, before or after `@c` and
   `@initpure`, sets `DclIntrinsic` and lets the declaration end without a body.
   `@c` beside it is `ErrorCAttr`; `extern` is `ErrorBadExtern`
   (`parseExternFnCheck`). `dclInfoJoin` keeps the fact.
2. **Name resolution** (`fnDclNameRes`, then `intrinsicDclNameRes`), once the
   signature and any body are resolved:
   - the declaration must be of the core package (`intrinsicInCore`): a function
     of a module whose root module, having no owner, is named `core`, or a
     function taking no `self` of a plain struct such a module declares (not a
     generic type, whose functions are cloned per instance, nor a trait); else
     `ErrorIntrinsicPlace`;
   - its name must be in the registry, else `ErrorIntrinsicName`;
   - its signature must match the entry's shapes, else `ErrorIntrinsicSig`. In a
     generic template `*T` is still a `DerefTag`, because a type parameter is not
     yet a type (`cloneStarNode`), so both are accepted. An atomic ordering is
     core's enum named `MemOrder` (`memOrderEnum`, known by name and package as
     `TypeRecord` is), and compareSwap's result the tuple `T, bool`;
   - a body the entry allows no fallback for, or no body where there is no
     lowering, is `ErrorIntrinsicBody`.
   A declaration that passes either keeps its body as an **inline** function
   (forced fallback, or no lowering), or has its value replaced by an
   `IntrinsicNode` whose `typearg` is a use of the type parameter.
3. **Instantiation.** Cloning a generic intrinsic clones the node
   (`cloneIntrinsicNode`), and the use of `T` is substituted like any other, so
   each instance carries the Cone type it is for.
4. **Type check** (`fnDclTypeCheck`). First, for an entry with a type class,
   lowered or not, `intrinsicClassCheck` reads `T` from the instance's first
   parameter, the pointee of a `*T` (the atomic operations) or a `T` itself (an
   integer's bit operations), and refuses one outside the class with
   `ErrorIntrinsicType`, before a fallback body is checked. It is reported at
   the outermost place that instantiated it, where the program chose the type,
   and once there: a generic type whose methods call `atomicAdd[T]` for a `T`
   it does not constrain is refused at the program's `Bump[bool]`, by the first
   of those methods, not in the generic's source once per method. (core's
   `Atomic[T]` says with `where T is Integer` that its `add` exists only for
   an integer, so an `Atomic[bool]` never reaches this.) Then `intrinsicDclTypeCheck`: a declared
   intrinsic's instance has no body to check; its `typearg` is type checked and
   must have a size (`itypeNoSizeCause`), else `ErrorIntrinsicType`, reported at
   the call that instantiated it (`instnode`), not in core. A call of
   `writeRaw`, `moveRaw` or `moveRawInto` is also noted, where it is made (`regionTracedRawCall`,
   from `fnCallFinalizeArgs`), for the rule that no traced reference is placed in
   raw memory unless the method making the call belongs to a type declaring `GcTraceElements`
   (`ErrorTracedRaw`), judged once type check has finished and reported at the
   outermost instantiation — a collection's in the program's source, where it was
   reached through the collection's body ([What a region is](module.md)); once
   for each place the program chose a type.
5. **The call** (`fnCallFinalizeArgs` → `intrinsicCallCheck`), once its
   arguments are coerced and its defaults appended: each argument an entry's
   `ShapeOrder` parameter receives must be a constant `MemOrder`, a variant's
   literal or a `const` holding one, seen through the coercion to the enum
   (`intrinsicOrderOf`), else `ErrorAtomicConst`; and one the operation allows,
   else `ErrorAtomicOrder`: a load's `Release` or `AcqRel`, a store's `Acquire`
   or `AcqRel`, a compareSwap failure ordering of `Release` or `AcqRel` or
   stronger than its success ordering. Every call to a function carrying
   `DclIntrinsic` is asked, lowered or not.
6. **Flow** sees an ordinary call: an argument passed by value is moved into it,
   as `writeRaw`'s value is. A fallback body is walked as any function's, but
   its walk lets a move out through a raw pointer through (`FlowState.intrinsic`):
   `readRaw`'s `{*p}` is the one place a value is moved out of raw memory, which
   is refused anywhere else (`ErrorMoveRawPtr`).
7. **Generation** (`genlDeclaredIntrinsic`), dispatched by kind before the C-built
   kinds' LLVM-type switch. An atomic operation is caught earlier, in
   `genlFnCall` (`intrinsicAtomicCallee`), where the call's arguments are still
   at hand: `genlAtomicIntrinsic` reads its orderings from them
   (`intrinsicCallOrders`), which type check has already found allowed. So is
   a `writeRaw` whose value is a construction by a declared init
   (`intrinsicCallIs`), before its value is evaluated, so that the init fills
   the place written to.

## Each kind, and how LLVM implements it

| Kind | Phase | LLVM implementation |
| --- | --- | --- |
| `sizeof[T]` | constant | `LLVMABISizeOfType` (alloc size, tail padding included), `genlSizeof` |
| `alignof[T]` | constant | `LLVMABIAlignmentOfType`, `genlAlignof` |
| `needsFinal[T]` | constant | `itypeNeedsFinal`, a front-end question, emitted as an `i1` |
| `finalize[T]` | expansion | `genlFinalizeAt`: release an owning reference; a struct's or an enum's drop; a tuple's elements, an array's in element order |
| `sliceFromParts[T]`, `…Mut`, `…Uni`, `uniArrayFromParts[T]` (an owner, `Uni[Array[T]]`, is the same pair) | expansion | two `insertvalue`s into the `{ptr, usize}` pair; a null `p` is first replaced by the element's ABI alignment as an address (a `select`), because a slice's pointer word is never null: an `Option` of a slice reads null as `None` |
| `readRaw[T]` | expansion | a load (`%rawread`) |
| `writeRaw[T]` | expansion | a store; where the value is a construction by a declared init, `T(...)`, the init is called with the pointer as its `self`, filling it in place (`genlFnCall`, `genlNewInto`), as an allocation's value is: so an init that uses its `self`'s address -- an actor's, sending through its own handle -- sees where the value stays |
| `spinHint` | operation | a call of `llvm.x86.sse2.pause` on an x86 triple (`x86_64`, `i386`, `i686`, `amd64`), of `llvm.aarch64.hint(i32 1)` (yield) on an `aarch64` or `arm64` triple, nothing on any other triple and on a GPU or WebAssembly target. Neither LLVM intrinsic is overloaded, so it uses `LLVMGetIntrinsicDeclaration` with no types, not `genlCallLlvmIntrinsic`. Declared in `mem` with an empty fallback body |
| `prefetch[T]` | operation | a call of `llvm.prefetch` overloaded on the argument's pointer type, with constants `i32 0` (read), `i32 3` (high locality) and `i32 1` (data cache); nothing on a GPU or WebAssembly target (`gen->opt->gpu`, `gen->opt->wasm`), the argument having been evaluated before the lowering is reached. Declared in `mem` with an empty fallback body |
| `moveRaw[T]` | operation | `LLVMBuildMemMove` of `count * sizeof(T)` bytes; no write barrier, for moves inside one container |
| `moveRawInto[T]` | operation | the same `LLVMBuildMemMove`, then, only where `itypeHoldsBarriered(T)`, a loop over `count` calling `genlBarrierAt` on each value now at `to`; for any other `T` it is `moveRaw` exactly. For moves from one container into another (`appendList`, `appendSlice`, the piece join) |
| `forget[T]` | expansion | nothing: the value is moved into the call, which has no body to finalize it; no code |
| `typeRecord[T]` | constant | the address of T's record, a private constant `genlTypeRecord` builds once per object |
| `holdsTraced[T]` | constant | `itypeHoldsTraced`, a front-end question, emitted as an `i1` |
| `trace[T]` | expansion | `genlTraceAt`: each traced reference the value holds, loaded and, where not null, handed to its region's `mark` with its permission and `mode` where `mark` takes them |
| `traceRoots` | expansion | a call to conestd's `cone_traceRoots(mode)`, which walks the chain of frames each function holding traced references links ([Generation](../phases/generation.md), "Roots") and calls each root's record's trace |
| `atomicLoad[T]`, `atomicStore[T]` | operation | a `load atomic` or `store atomic` with the call's ordering, `genlAtomicIntrinsic` |
| `atomicSwap[T]`, `atomicAdd[T]` … `atomicXor[T]` | operation | an `atomicrmw` (`xchg`, `add`, `sub`, `and`, `or`, `xor`), answering the value before |
| `atomicMin[T]`, `atomicMax[T]` | operation | an `atomicrmw` `min` and `max` for a signed `T`, `umin` and `umax` for an unsigned one (`ClassInt`) |
| `atomicCompareSwap[T]` | operation | a strong `cmpxchg` with both orderings, its `{T, i1}` rebuilt as the result tuple. On a GPU target each atomic is settled after the pipeline, its scope its memory's, and a `cmpxchg` made LLVM's `llvm.spv.cmpxchg` ([Generation](../phases/generation.md), "What invocations share") |
| `workgroupBarrier`, `storageBarrier` | operation | on a GPU target a call to `llvm.spv.group.memory.barrier.with.group.sync` or `llvm.spv.device.memory.barrier.with.group.sync` (`genlGpuBarrier`); on a native target a load of conestd's thread-local `cone_barrierHook` and, where it is not null, a call of it with `cone_barrierCtx` and the kind, 0 or 1 (`genlCpuBarrier`; [Generation](../phases/generation.md), "Barriers on the CPU"); on WebAssembly nothing. Declared at core's top level with an empty fallback body, beside `setBarrierHook` and `clearBarrierHook`, which are conestd's |
| `srcFile`, `srcLine` | expansion | constants of where the call is, the source file's name without its folders, as `&str` (`ShapeStr`; a private constant, one per file per module, laid out as the slice it shares a layout with) and the line, `genlFnCall`. Declared at core's top level rather than in `mem`. Each may be a parameter's default value, the one default that is not a literal (`varDclTypeCheck`); a `srcFile()` default under the cast that makes the text the `&Array[u8]` a parameter declares counts as one (`intrinsicIsSrcDefault`). `fnCallFinalizeArgs` appends a copy placed at the call taking the default (`intrinsicSrcCallAt`, which copies that cast too), so each call answers its own place. Written in a macro's body, each answers where the macro is used: `macroExpand` sets `CloneState.srcsite` to the outermost use (`macroSrcSite`), and `cloneFnCallNode` places a call to either there, while an argument keeps its own place ([generic](generic.md), "Macros") |
| `countOnes[T]`, `leadingZeros[T]`, `trailingZeros[T]` | operation | `llvm.ctpop`, and `llvm.ctlz` and `llvm.cttz` told 0 is not poison (`is_zero_poison` false), so 0 counts as the width; the count resized to an `i32`, `genlBitIntrinsic`. `T` an integer of 8 to 64 bits (`ClassInt`) |
| `rotateLeft[T]`, `rotateRight[T]` | operation | `llvm.fshl` and `llvm.fshr` with `x` as both halves, the `u32` amount resized to `T`; the funnel shifts take it modulo the width themselves |
| `shlMasked[T]`, `shrMasked[T]` | operation | the amount resized to `T` and anded with width - 1 (the width a power of two, so that is modulo the width), then `shl`, or `ashr` for a signed `T` and `lshr` for an unsigned one |
| `abs[T]` | operation | a float's `llvm.fabs`; an integer's `llvm.abs` with `is_int_min_poison` false, so the smallest value wraps to itself as `-x` does. `T` a signed integer of 8 to 64 bits or a float (`ClassSigned \| ClassFloat`); `genlNumberIntrinsic` |
| `min[T]`, `max[T]` | operation | a float's `llvm.minimum` and `llvm.maximum` (a NaN in either gives a NaN, and `-0.0` is below `0.0`, as the vector reductions `fminimum` and `fmaximum` are), an integer's `llvm.smin`/`smax` or `llvm.umin`/`umax` by signedness. `T` an integer or a float |
| `clamp[T]` | operation | `max(x, lo)` then `min(_, hi)`, each as `min` and `max` above, so a NaN in any of the three gives a NaN and `lo > hi` gives `hi`. `T` an integer or a float. A kernel's float `min`, `max` and `clamp` keep SPIR-V's `NMin` and `NMax`, a stated exception to the NaN answer (generation.md, the SPIR-V section) |
| `floor[T]`, `ceil[T]`, `round[T]`, `fma[T]` | operation | `llvm.floor`, `llvm.ceil`, `llvm.round` (half away from zero, never `roundeven`) and `llvm.fma`. `T` a float (`ClassFloat`) |
| `blackBox[T]` | operation | `trust` 0. The argument stored in an entry-block slot (`genlAlloca`), a call of an empty inline asm (`LLVMGetInlineAsm`, string `""`, constraints `"r,~{memory}"`, side effects on, type `void(ptr)`) on the slot's address, and the slot loaded back: about 0.3 ns, no atomic. Side effects stop deletion and hoisting; the memory clobber makes the slot's contents unknown after the call, which is how this lowering works and not a promise of the contract (the manual says only that the optimiser assumes nothing of the value). On a GPU or WebAssembly target the argument is returned as it is. Declared in `mem` with the fallback body `{ v }`. Checked by `intrinsic_blackbox` (values, lowered and through the fallback) and `intrinsic_genllvm_blackbox` (optimized IR) |
| `mulFold` | operation | both `u64`s zero-extended to `i128`, one `mul`, the product's high half `lshr` 64, and the two halves `trunc`ated and xored (`genlDeclaredIntrinsic`): one multiply on a 64-bit target. Declared in `mem` with a fallback body that forms the product from 32-bit halves, which `intrinsic_mulfold` checks against the lowering. The mixing step of core's `Hasher` ([struct](struct.md), "Hash") |

**Facts of the build are not intrinsics.** `isDebugBuild`, `isWindows`,
`isLinux`, `isMacOS`, `isWasm`, `isDefined` and `definedInt`, and
`intrinsicBuildConst` with them, are gone; the parser reads `#os`, `#arch`,
`#debug`, `#defined` and `#define` in an `#if` (`parser/parsemeta.c`) and drops
the untaken branches, so generation has no build-constant path.

Each atomic instruction is aligned as `T` is (`LLVMABIAlignmentOfType`), and
its ordering is LLVM's name for the `MemOrder` (`genlAtomicOrdering`: `Relaxed`
is `monotonic`). A `bool` is an `i1` in a byte, and LLVM's atomics take no
`i1`, so it is operated on as that byte: the value zero-extended in, the result
truncated out.

`finalize` runs what a region-held value's death runs, less the region's `free`
(`genlRegionDeath`), which is what a local's death at its scope's end runs: its
`final`, its fields that need it, then the owners it holds; a tuple element by
element, an array in element order. `itypeNeedsFinal` is true exactly when that
does something.

`typeRecord`'s result is the one registry shape that is not built from `T`: a
pointer to core's struct named `TypeRecord` (`typeRecordIsPtr`, shape
`ShapePtrTypeRecord`), which the declaration's result names and generation
builds. The record's finalizer is `finalize`'s expansion made a function of
its own, and its trace `trace`'s; what the record holds, and why each slot is
never null, is
[Generation](../phases/generation.md), "The allocation header". The same record
is what a region whose `alloc` takes `ty: *TypeRecord` is handed
([What a region is](module.md)). Accepting core's `typeRecord` declaration
also remembers the struct its result points at (`typeRecordStruct`), which is
how generation builds a root map's records, where no declaration names the
type.

`mem` also holds one function that is no intrinsic: `sliceEq[T](a &Array[T],
b &Array[T]) bool`, what `==` and `!=` on two slices call ([fncall](fncall.md), "A
comparison of two slices compares their elements"). Its body is its
implementation, compiled as any generic function's, and it has no registry
entry; the compiler knows it the way it knows `TypeRecord`, by its name and its
package, and `sliceEqDclNameRes` holds the declaration to that one signature
(`ErrorIntrinsicSig` otherwise) and remembers it (`sliceEqFn`). So are
`tupleEq2[A, B]`, `tupleEq3` and `tupleEq4`, what `==` on two tuples calls
([fncall](fncall.md), "A comparison of two tuples compares their elements"):
`tupleEqDclNameRes` remembers each generic declaration with a body (`tupleEqFn`).

## Hazards

- **The constants are the target layout's, read at generation.** `sizeof` and
  `alignof` are constants in the IR, but the type checker cannot fold them: Cone
  does not compute layout itself, so neither can be an array length yet.
- **`trust` is recorded, not enforced.** The registry marks `finalize`, both
  slice constructors, the three raw operations and the atomic operations;
  `trust` does not exist (`doc/design/safety.md`).
- **An ordering is read from the call's arguments, so it must stay a constant
  there.** Type check and generation each look through the coercion to
  `MemOrder` and any `const` to a variant's literal (`intrinsicOrderOf`); a
  change that folded or hoisted the argument into something else would make
  generation's `errorUnreachable` fire rather than a diagnostic. No intrinsic
  declares a default ordering. A parameter's default may now be a variant of a
  payload-less enum such as `MemOrder` (`litIsEnumVariant`), so one could; that
  has not been tried against `intrinsicOrderOf`.
- **`mem` is a struct because a submodule of core cannot be reached**, measured:
  a direct compile finds core on the package search path as the one file
  `core/src/core.cone`, and the sweep reads no file beside it (its folder is
  `src`, not `core`), so a submodule file there is never read; under Congo, core's
  include file writes a submodule only as a private, pruned block of what the
  root reaches ([Module](module.md), "Generating the include file"), so no
  importer can name `core.mem`; and no module can name `core` itself (the
  prelude import binds no name, and `import core` is `ErrorDupImport`). Congo's
  compile of core would also give a submodule of core the prelude import of core,
  a loop (`ErrorImportLoop`). `mem` is `@opaque`, so it holds no value. Its one
  name is still folded into every module, as a public submodule of core would be
  (`intrinsic_nameres_submodule`, where a folder-laid-out core is swept).

## Where it lives

| Step | File, function |
| --- | --- |
| lexer keyword | `lexer.c`, `IntrinsicAttrToken` |
| parse | `parsefnflow.c` `parseFn`; `parsemod.c` `parseExternFnCheck` |
| registry and checks | `ir/stmt/intrinsic.c`: `intrinsicRegistry`, `intrinsicDclNameRes`, `intrinsicDclTypeCheck`, `intrinsicClassCheck`, `intrinsicCallCheck`; `sliceEqDclNameRes`, `sliceEqFn` for `mem.sliceEq` |
| hooks | `fndcl.c` `fnDclNameRes`, `fnDclTypeCheck`, `fnDclIsExpanded`; `fncall.c` `fnCallFinalizeArgs` |
| forced fallback | `--intrinsic-fallback` → `intrinsicForceFallback` (`conec.c`) |
| generation | `genlexpr.c` `genlDeclaredIntrinsic`, `genlBitIntrinsic`, `genlAtomicIntrinsic` (from `genlFnCall`); `genlalloc.c` `genlFinalizeAt`, `genlTypeRecord`, `genlTraceAt`; `genltype.c` `genlAlignof` |
| a number's math methods | `corenumber.c` `nbrMathMethods`; a vector's, `vector.c` `vecAddLanewise`; `genlexpr.c` `genlNumberIntrinsic` |
| an integer's bit methods | `corenumber.c` `nbrBitMethods`; its `hash`, `nbrAddHashMethods` and `fncall.c` `fnCallHashNumber` |
| a number's `toText` | `corenumber.c` `nbrAddTextMethods` and `fncall.c` `fnCallTextNumber` |
| a float's encoding (`bits`, `exponent`, `mantissa`, `signBit`, and the static `f32.fromBits`) | `corenumber.c` `nbrFloatBitMethods` (kinds `FloatBitsIntrinsic` to `FloatSignBitIntrinsic`, built in C, no registry entry, no Cone declaration since the integer type follows the width); `genlexpr.c` `genlFloatBits`; the static path `fncall.c` `fnCallNumberStatic`. The `fromBits` declaration is marked `TypeChecked` because a call by name demands the declaration's check and a number type has no struct or module to check it under |
| declarations | `packages/core/src/core.cone`, `struct @opaque mem` and `enum MemOrder` |
| tests | `test/cases/intrinsic/` |

## CPU-feature intrinsics (row 1214)

Declared in `mem` beside the others, with no fallback body, lowered in `genlDeclaredIntrinsic`
(`genllvm/genlexpr.c`). `@target("...")` on a function (`parseTargetAttr`, `FnDclNode.target`) gives it
LLVM's `target-features` string (`genlFn`); the names are `targetFeatureKnown`'s: `sse4.1`, `ssse3`,
`sse4.2`, `aes`, `pclmul`, `sha`, `fma`, `avx2`, `vpclmulqdq` and `avx512f`. LLVM's `+fma`, `+avx2`, `+vpclmulqdq`
and `+avx512f` imply `avx`, so a function naming one of them is VEX or EVEX encoded and is called only after the same
`cpuHas` (which also asks the OS for the register state: the YMM state for `fma`, `avx2` and `vpclmulqdq`; for
`avx512f` the opmask and ZMM state too, XCR0 bits 1, 2, 5, 6 and 7). `avx2` is leaf 7 ebx bit 5, `avx512f` ebx bit
16, `vpclmulqdq` ecx bit 10. conestd's `cone_powf` is such a pair of functions (`math32pow.cone`).

| Intrinsic | Phase | Lowering |
|---|---|---|
| `sha256rnds2[T]`, `sha256msg1[T]`, `sha256msg2[T]` | operation | a call of `llvm.x86.sha256rnds2` / `msg1` / `msg2` on `<4 x i32>`; T is `Vector[u32, 4]` only (`ClassVecU32x4`). A call outside a function whose `@target` names `sha` is `ErrorTargetNeeded` (`intrinsicTargetCheck`, from `fnCallFinalizeArgs`); on a target that is not x86, generation reports `ErrorTargetNeeded` too |
| `clmul[T]` | operation | a call of `llvm.x86.pclmulqdq`, `.256` or `.512` on `<2 x i64>`, `<4 x i64>` or `<8 x i64>` by T's lane count, the carry-less product of one lane of each operand in every 128-bit part; T is `Vector[u64, 2]`, `[u64, 4]` or `[u64, 8]` only (`ClassVecU64Parts`). The third argument, `halves: u32`, is the instruction's immediate (bit 0 takes `a`'s upper lane, bit 4 `b`'s, the same in every part): a literal or a const holding one, 0x00, 0x01, 0x10 or 0x11, else `ErrorClmulHalves` (`intrinsicCallCheck`). A call outside a function whose `@target` names what T's width needs (`pclmul`; `vpclmulqdq`; `vpclmulqdq` and `avx512f`) is `ErrorTargetNeeded`; on a target that is not x86, generation reports it too |
| `cpuHas(feature: &str)` | operation | the argument must be a string literal naming a known feature (`ErrorTargetFeature`). On x86 a call of the internal function `cone.cpufeatures`, which is `alwaysinline`, so each use loads the cached mask (the internal global `cone.cpufeatures.cache`) and tests it where it stands; only while the mask is 0 does it call `cone.cpufeatures.ask` (`noinline`, `cold`), which asks `cpuid` (leaf 1 ecx, leaf 7 ebx and ecx, inline asm one register at a time, since the C ABI pass rewrites a struct-returning asm call) once and caches a mask in an internal global (`fma`, `avx2` and `vpclmulqdq` also need OSXSAVE, AVX and XCR0's XMM and YMM bits, `avx512f` XCR0's bits 1, 2, 5, 6 and 7, read with `xgetbv`); constant false on any other target, a GPU or WebAssembly |
