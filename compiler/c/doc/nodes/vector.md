`VectorNode` is the SIMD vector type, `Vector[T, N]`: N lanes of one number type, lowered to
LLVM's `<N x T>`. It is a type of the compiler's own, as the array type is, and unlike it a
type that **has methods**: its operators and lane methods are made when the type is checked,
as intrinsics, and its conversions and construction are type literals that generation
expands. There is no `Vector` struct in Cone source, so everything about it lives in two files, `ir/types/vector.c` and
`genllvm/genlvector.c`.

**At a glance.** Name resolution lowers the bracketed call on `Vector` into the node
(`vectorTypeLower`). Type check checks the lane type and the count, makes the mask the type's
comparisons give, and fills the namespace with the operators its lane type allows
(`vectorTypeCheck`, `vectorMethods`). Method selection finds them as it finds a number's. Several
things are not a method and are lowered in `fncall.c` or `destruct.c`: a number beside a vector,
`.from`, `select`, `join`, an index, a lane name (`v.x`) and a field list (`v.(2, 0)`). Generation
expands each intrinsic on the whole `<N x T>`.

*Provenance: read from source and measured, October 2026.*

## Shape

| Field | Meaning |
| --- | --- |
| `dimens` | one node, the number of lanes: a `ULitNode` once checked (1 through `VectorMaxLanes`, 64), a use of a generic's value parameter in a template |
| `elems` | one node, the lane type: an integer or float type, or `bool` |
| `mask` | what a comparison of these lanes gives: a `Vector[bool, N]` of its own, or the vector itself when it is one. NULL until checked, and **NULL for a vector refused** (a lane type or count that was not allowed), which is how later code knows it was reported |
| namespace, `nodelist` | an `INsTypeNode`: the operators and methods `vectorMethods` made. Each node has its own; none is shared |

`isMethodType` is true of the tag (`nodeTagFacts`: a type, no name, supports methods), and
`isNamedNode` false. `inodeGetName` answers `Vector` for diagnostics. Type identity is structural
(`vectorEqual`: the same lane type and count, as `arrayEqual` is), so two written `Vector[f32, 4]` are
one type, and a vector is a copy type with no flags of its own: the lane type is a number.

## Constructors

- `newVectorNode`: empty, for `vectorTypeLower` and `cloneVectorNode`.
- `cloneVectorNode`: a clone made for a generic's instance has **no namespace of its own copied
  from the template's**: `iNsTypeInit` makes a fresh one, the checked flags are cleared, and the
  clone is checked as a new type is. Copying the dictionary would have made every instance share
  its template's methods and mask.
- `vectorNewConvert`: a `TypeLitTag` node whose type is the vector (or an array) and whose
  arguments are what generation converts: see below.

## Parse

None of its own. `Vector[f32, 4]` parses as an index of the name `Vector` by two arguments, the call
shape every generic is written in.

## Name resolution

`Vector` is a name every module reaches (`stdlibInit` binds `vectorTypeDcl`, a struct with no
fields and the flags of an opaque declaration, as it does `Array`), so a module cannot declare its
own. `fnCallNameRes` hands the call to `vectorTypeLower` when its head names it, which builds the
`VectorNode` from the lane type and the count and refuses any other shape (`ErrorVectorArgs`: one
argument, three, a count first, a bare number). `Vector` alone, with no brackets, is refused where
it is checked as a type (`nameUseTypeCheckType`, the same code).

## Type check

`vectorTypeCheck` refuses a count that is not an integer literal from 1 through 64
(`ErrorVectorLanes`) and a lane type that is not an integer, float or `bool` type (`ErrorVectorElem`;
`char` is a code point, not a number), then builds the mask and the methods. An error leaves `mask`
NULL and the namespace empty, and the contents of a construction of that type say nothing more.

`vectorMethods` gives a vector the methods its lane type has:

| Lanes | Operators and methods |
| --- | --- |
| float | `+ - * / %`, unary `-`, `== != < <= > >=`, `sqrt sin cos`, `floor ceil round fma`, `abs`, `min max clamp` (lane-wise), `sum product min max` (reductions) |
| integer | the above less `sqrt sin cos floor ceil round fma` (and `abs` for an unsigned lane), and `~ & \| ^ << >>` |
| `bool` (a mask) | `~ & \| ^ == !=`, `any all` |

Each is a `FnDclNode` of `FlagMethFld | FlagPub` whose value is the same `IntrinsicNode` the
scalar has (`AddIntrinsic`, `SDivIntrinsic` for a signed lane, `SLtIntrinsic`, and so on) or one of
the reductions and mask tests (`VecSumIntrinsic` ... `VecAllIntrinsic`, and `VecBitsIntrinsic`, which bitcasts the `<N x i1>` to an N-bit integer and widens it to `u64`, reversing the lanes first on a big-endian target; built in C beside the number
types' rather than declared in `core`, because the type has no Cone declaration to hang a generic
over). `-` is two overloads, as a number's. `abs`, `min` and `max` with one argument, `floor`, `ceil`,
`round` and `fma` are not Vec* kinds: they are the *declared* number intrinsics (`AbsIntrinsic` ...
`FmaIntrinsic`, [intrinsic](intrinsic.md)) with the vector type as the node's `typearg`
(`vecAddLanewise`), so `genlNumberIntrinsic` lowers them for a number and a vector alike. **New vector
maths goes this way**: a declared number intrinsic given to the vector by `vecAddLanewise`, not a new
Vec* kind. `intrinsicDclTypeCheck` never sees that vector `typearg` (it is set on a method, not
inferred at a call of the declared intrinsic), so no check runs there: a number of the wrong type
beside a vector is caught by `vectorBroadcastOperand` instead (`ErrorVectorMixed`, 1555). `fma`'s
parameters are named `y` and `z` on a vector as on a number, `clamp`'s `lo` and `hi`, and the lane-wise `min` and `max`'s
`other`. `min` and
`max` are an **overload set by argument count**: the reduction (`VecMinIntrinsic`, no argument) and the
lane-wise form (`MinIntrinsic`, one vector), each a private candidate joining the public name, so
`v.min()` is a number and `v.min(w)` a vector. A comparison returns the mask. Because they are
ordinary methods, `fnCallLowerMethod` selects them, and a vector's `+=` is rewritten to `+` as a
number's is.

What `fncall.c` lowers itself, each in a hook of `fnCallLowerMethodOn` or the dispatch:

- **A number beside a vector**, `v * 2.0` and `2.0 * v` (`vectorBroadcastOperand`; also the numbers
  among the arguments of `v.min(0.0)`, `v.max(0.0)`, `v.clamp(0.0, 1.0)` and `v.fma(2.0, w)`, where the receiver is the
  vector). The number is
  coerced to the lane type (a literal takes it, a number of another type is `ErrorVectorMixed`) and
  wrapped in a type literal of the vector type whose one argument it is, so both operands are vectors
  by selection. A mixed pair of vectors is reported by `vectorNoCandidate`.
- **`m.select(a, b)`** (`vectorSelectLower`): its two arguments are a vector of any lane type of the
  mask's count, which no signature says, so the call is checked here and becomes a type literal of
  three arguments: the mask, `a`, `b`.
- **`Vector[T, N].from(x)`** and `Array[T, N].from(v)` (`vectorFromCall`), tried before the number
  types' `from`: an array of the lanes, a vector of the same count, or the vector for an array. The
  call becomes a type literal with the one argument.
- **`v[i]`** (`fnCallArrIndex` with `vectorIndex`): an `ArrIndexTag` of the lane type. A borrow or
  range of a lane is `ErrorVectorIndex`. A mask's lane is the same node but **no place**
  (`vectorIsMaskLane`): `iexpIsLval` says no, so writing it is `ErrorVectorIndex` (`iexpIsLvalError`), and
  generation extracts the bit from the mask's value (`genlMaskLane`) instead of taking an address (a
  mask's bits have none).
- **`v.x`** (`vectorLaneName`, called in `fnCallTypeCheck` once the receiver is checked): a single-letter
  member named x, y, z or w on a vector becomes the index `v[0]` .. `v[3]` and is checked as one, so it is
  a place. A vector of more than four lanes, or a name past its count, is `ErrorVectorPick`. A name
  that is not one of the four is looked up as any member is (and refused as one).
- **`v.(3, 2, 1, 0)`** (`vectorPickLower`, called from `destructTypeCheck`): the parser makes the field
  list a `DestructNode` for any value; type check, seeing a vector (or a reference to one, dereferenced
  here), replaces it with a type literal of the result type whose arguments are the vector and then each
  position as a `ULitNode`. The result is a vector of that many lanes, made and checked on the spot
  (`vectorMakeType`, so its type is a fresh node equal by `vectorEqual`), or for one position the lane's
  own type. Positions are numbers or the names x y z w; a repeated position is allowed (a struct's field
  list refuses a repeat, so `destructCheckNames` leaves the first repeat for `destructTypeCheck` to report
  once it knows the type). A pick is a value, never a place.
- **`a.join(b)`** (`vectorJoinLower`, beside `select` in `fnCallLowerMethodOn`): two vectors of one type
  become a type literal of two arguments whose type has twice the lanes (`ErrorVectorPick` past 64).
- **A type literal of a vector type is one of four things**, told by its arguments (`vectorLitKind`):
  one argument is a conversion or a broadcast; two vectors is a join; the vector then literal positions
  is a pick; the mask and two vectors is a select.
- **`Vector[T, N].load(s, at)`** and **`v.store(s, at)`** are declared in the vector's namespace
  (`vectorSliceMethods`) with signatures over `&Array[T]` and `&mut Array[T]` (checked when made, so
  a fixed array's borrow coerces to them as it does to any function's slice), and the intrinsic kinds
  `VecLoadIntrinsic` and `VecStoreIntrinsic`. `load` belongs to the type, not a value: `vectorStaticCall`
  replaces the type and the name in the call with the name of that declaration, which `fnCallTypeCheck`
  then calls as it does any function (the declaration is marked type checked, having no body to check).
  `vectorStaticCall` asks for the vector type in the call, so `fnCallPathThroughAlias` puts it there for
  an alias first ([fncall](fncall.md), "The path collapse"). A mask has neither (`ErrorVectorSlice`).
- **A vector's contents**, `Vector[f32, 4]() <- 1.0, 2.0, ...` (`contentsLowerVector`): lowered as the
  array of the same lane type and count whose contents they are (`contentsArrayLit`: every form an
  array's contents take, a repeated value evaluated once for each lane), converted by a type
  literal. So the vector's contents are the array's, by construction.

A type literal of a vector or array type is never a literal (`typeLitIsLiteral`), so a global
cannot be initialized with a vector: there is none to write.

## Flow and generation

Flow has nothing of its own: a vector is a number-sized copy value, and a type literal of it is
an expression whose arguments are read. `genlType` gives `LLVMVectorType`; size and alignment are
LLVM's (a vector is aligned as its whole is, a count that is not a power of two is padded up),
which `mem.sizeof` and a struct's layout read. `genlFnCallInternal` sends an intrinsic whose first
argument is an LLVM vector to `genlVectorIntrinsic` (genlvector.c). What differs from a scalar:

- an integer `/` and `%` compare the divisor with zero and, for signed lanes, the dividend with the
  type's minimum beside the divisor with -1, reduce each to one flag (`llvm.vector.reduce.or`), and
  branch once to a panic (`PanicDivide`, `cone_panicDivide` in conestd) before the `sdiv`;
- a float `%` is `frem` on the whole vector, with no check, as a scalar float's is;
- `abs`, lane-wise `min`, `max` and `clamp`, `floor`, `ceil`, `round` and `fma` are LLVM's own intrinsics
  overloaded on the vector (`llvm.fabs.v4f32`, `llvm.minimum`, `llvm.smin`, `llvm.round`,
  `llvm.fma`...), chosen from the lane type by `genlNumberIntrinsic` (genlexpr.c), the code a number's
  call uses;
- a shift compares each lane's amount with the width and selects, as `genlShift` does a scalar's;
- `sum` and `product` of floats are `llvm.vector.reduce.fadd` and `fmul` with no `reassoc` flag, so
  they add in lane order, started at -0.0 and 1.0; `min` and `max` of floats are `reduce.fminimum` and
  `fmaximum`, a NaN lane giving a NaN;
- a type literal converts: an array to a vector and back by a store and a load of the vector's slot
  (a mask, whose lanes are one bit in a vector and a byte in an array, lane by lane), a vector to a
  vector lane by lane (a float into an integer saturates, `genlFloatToInt`), a mask's
  select (`LLVMBuildSelect`), and a number put in every lane (insert and shuffle).
- a float into an integer is `llvm.fptosi.sat`/`fptoui.sat`, except over a vector on x86 into
  lanes of 32 bits or fewer. There LLVM's back end would split the intrinsic into one scalar
  convert a lane, so the same answers come from compares and selects around a plain conversion that
  sees 0.0 in every lane out of range, which is packed (`cvttps2dq` or `cvttpd2dq`). 64-bit integer
  lanes keep the intrinsic: SSE has no packed convert into them. So do a scalar, and wasm and
  AArch64, whose own converts saturate. A GPU always takes the compares.
- an index is the lane's address in the vector's memory (`genlVectorLane`, bounds checked against
  the count with `genlBoundsCheck`), so `v[i] = x` stores a scalar. The optimizer turns that into
  an insert where the vector lives in a register.
- a join is one `shufflevector` of the two vectors with the mask 0 .. 2N-1, and a pick is a
  `shufflevector` of its vector (with `poison` as the second) at the positions; a pick of a join is
  made from the join's two vectors directly, so `a.join(b).(0, 4, 1, 5)` is the one `shufflevector`
  and the eight-lane one is never emitted (`genlVectorShuffle`). One position is an `extractelement`.
- `load` and `store` check the span once (`genlSliceSpan`): `at` below `count - N + 1`, the number of
  positions the span can start at (0 when `count < N`), so no sum overflows. That limit depends on the
  slice alone and the optimizer computes it once outside a loop, leaving one comparison for each load.
  The panic is the
  index panic with the last lane's index
  (`at + N - 1`, saturating) and the count. The access is one `load <N x T>` or `store` with the
  *lane's* alignment, since a slice promises no more. A vector of 3 lanes touches 3 lanes' bytes, not
  the padded 4.
- `Vector[T, N].gather(s, idx)` and `v.scatter(s, idx)` (`VecGatherIntrinsic`, `VecScatterIntrinsic`,
  declared beside `load` and `store` in `vectorSliceMethods`, `gather` a function of the type named
  by `vectorStaticCall` as `load` is) take a `Vector[usize, N]` of indices (the vector's own type when the lane
  is `usize`). `genlGatherIndices` checks them all before anything is read or written: `icmp uge idx, splat(count)`,
  `reduce.or`, one branch to the index panic carrying the first lane out of range and the count; so a scatter
  that panics has written nothing. Then `getelementptr T, ptr, <N x i64> idx` and `llvm.masked.gather` /
  `llvm.masked.scatter` with every lane enabled (`genlGatherScatter`), the pointers marked `align` the
  lane's. LLVM 23's masked intrinsics carry no alignment operand: it is the parameter attribute. A repeated
  scatter index writes in lane order, which is LLVM's guarantee, so the highest lane wins. No unchecked
  form (it would need `trust`). A mask has neither (`ErrorVectorSlice`).
  What LLVM makes of them (probe, 13 Nov 2026): `--cpu generic` scalarises both (extract, scalar load,
  insert); `--cpu native` on an AVX2 machine uses `vpgatherqd`/`vpgatherqq` for gather (one for 4 lanes,
  two for 8, four for 16 of i32) and still scalarises scatter, which AVX2 lacks.
- a mask's lane is an `extractelement` of the mask's value at the checked index (`genlMaskLane`).

## Hazards

- **A node's namespace is its own.** `cloneVectorNode` and `newVectorNode` each make one; sharing
  a template's would share its mask and methods.
- **A vector refused has `mask == NULL`.** Code that goes on from a refused type (the contents
  lowering does) must test it, or it reports the same lane type again for every lane.
- **A vector argument of an `@c` function is passed as LLVM passes it,** not through the struct
  plan of "C-named functions and the C ABI" (generation.md): LLVM's x86 back end gives it C's
  convention for `__m128`, which `vector_c_abi` checks against the platform's C compiler.
