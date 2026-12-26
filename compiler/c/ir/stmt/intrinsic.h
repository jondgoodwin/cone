/** Handling for intrinsic nodes
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef intrinsic_h
#define intrinsic_h

// The various intrinsic functions supported by IntrinsicNode
enum IntrinsicFn {
    // Arithmetic
    NegIntrinsic,
    IsTrueIntrinsic,
    AddIntrinsic,
    SubIntrinsic,
    MulIntrinsic,
    DivIntrinsic,
    SDivIntrinsic,
    RemIntrinsic,
    SRemIntrinsic,
    IncrIntrinsic,
    DecrIntrinsic,
    IncrPostIntrinsic,
    DecrPostIntrinsic,
    DiffIntrinsic,  // subtract two pointers
    AddEqIntrinsic,
    SubEqIntrinsic,

    // Comparison
    EqIntrinsic,
    NeIntrinsic,
    LtIntrinsic,
    LeIntrinsic,
    GtIntrinsic,
    GeIntrinsic,
    SLtIntrinsic,
    SLeIntrinsic,
    SGtIntrinsic,
    SGeIntrinsic,

    // Three-way comparison, '<=>': an i32 -1, 0 or 1 as the first operand is
    // less than, equal to or greater than the second. Two floats that are
    // unordered (a NaN among them) answer 0
    CmpIntrinsic,
    SCmpIntrinsic,

    // An enum's equivalence, which reads the discriminant. Distinct from
    // EqIntrinsic because both arrive on a struct-shaped LLVM value, where a
    // slice's equality compares two words and an enum's compares one field.
    TagEqIntrinsic,
    TagNeIntrinsic,

    // An enum whose variants carry fields declares its '==' so that selection
    // finds it; type check then turns the call into one of the comparison the
    // compiler gave the enum (structSetEnumEqFn), or refuses it, naming the variant
    // that declares no '==' of its own for that comparison to call. Never
    // generated: type check replaces the call.
    NoEqIntrinsic,

    // A bool's '&&' and '||', declared on bool so that the operators are methods of the
    // left operand's type like any other's. The logic node stays their body (logicTypeCheck
    // finds these and goes on with it), so narrowing, folding and code generation are
    // the node's. Never generated: no call of them is made
    LogicAndIntrinsic,
    LogicOrIntrinsic,

    // An integer's or bool's 'hash': what core's Hash requires of every type that
    // is Hash, declared on each of them so that 'key.hash(h)' on a generic's key
    // reaches a method. Never generated: the call is rewritten at type check to
    // core's 'Hasher.writeU64' of the value's bits (fnCallHashNumber)
    HashNbrIntrinsic,

    // A number's, bool's or char's 'toText(self, out &uni TextOut)': the text of
    // the value, written into core's TextOut. Declared on each of them so that
    // 'x.toText(out)' in a generic, or written by hand, reaches a method. Never
    // generated: the call is rewritten at type check to the TextOut method that
    // writes that kind of value (fnCallTextNumber)
    TextNbrIntrinsic,

    // Bitwise
    NotIntrinsic,
    AndIntrinsic,
    OrIntrinsic,
    XorIntrinsic,
    ShlIntrinsic,
    ShrIntrinsic,
    SShrIntrinsic,

    // Reference methods
    CountIntrinsic,

    // Intrinsic functions
    SqrtIntrinsic,
    SinIntrinsic,
    CosIntrinsic,

    // A float's encoding, built in C beside the float type's other methods
    // (corenumber.c): no Cone declaration, since the integer type of the bits
    // follows the float's width. 'x.bits()', 'f32.fromBits(b)', 'x.exponent()',
    // 'x.mantissa()' and 'x.signBit()'. Each is one bit operation
    FloatBitsIntrinsic,
    FloatFromBitsIntrinsic,
    FloatExponentIntrinsic,
    FloatMantissaIntrinsic,
    FloatSignBitIntrinsic,

    // A vector's reductions and mask tests, over its lanes: built in C beside the
    // number types' (Vector[T, N] has no Cone declaration, being a type of the
    // compiler's own), and decided by the LLVM vector type of the argument.
    // The signed minimum and maximum are told apart from the unsigned
    VecSumIntrinsic,        // v.sum()
    VecProductIntrinsic,    // v.product()
    VecMinIntrinsic,        // v.min()
    VecSMinIntrinsic,
    VecMaxIntrinsic,        // v.max()
    VecSMaxIntrinsic,
    VecAnyIntrinsic,        // mask.any()
    VecAllIntrinsic,        // mask.all()
    VecBitsIntrinsic,       // mask.bits(): the lanes as the bits of a u64, lane i as bit i
    VecLoadIntrinsic,       // Vector[T, N].load(s, at): the lanes at s[at..at+N], bounds checked once
    VecStoreIntrinsic,      // v.store(s, at)
    VecGatherIntrinsic,     // Vector[T, N].gather(s, idx): the lanes s[idx[0]] ... s[idx[N-1]], every index checked first
    VecScatterIntrinsic,    // v.scatter(s, idx): the lanes to s[idx[i]], every index checked first; the highest lane wins a repeat

    // The program's stitched lifecycle (genlStitch): every module's 'init' in
    // dependency order, and every module's finalizer in exactly the reverse.
    // Functions of no parameters, not methods, so no first argument decides them
    InitAllIntrinsic,
    FinalAllIntrinsic,

    // Declared in Cone, in core, with '@intrinsic' (safe-intrinsics.html), and
    // defined by the registry in intrinsic.c in Cone's terms. Unlike the kinds
    // above, generation never asks the LLVM type of an argument what one of
    // these means: the type it acts on is the Cone type its node carries
    // ('typearg'), fixed when its instance was type checked.
    SizeofIntrinsic,        // sizeof[T]() usize
    AlignofIntrinsic,       // alignof[T]() usize
    NeedsFinalIntrinsic,    // needsFinal[T]() bool
    FinalizeIntrinsic,      // finalize[T](p: *T)
    SliceFromPartsIntrinsic,    // sliceFromParts[T](p: *T, len: usize) &Array[T]
    SliceFromPartsMutIntrinsic, // sliceFromPartsMut[T](p: *T, len: usize) &mut Array[T]
    SliceFromPartsUniIntrinsic, // sliceFromPartsUni[T](p: *T, len: usize) &uni Array[T]
    UniArrayFromPartsIntrinsic, // uniArrayFromParts[T](p: *T, n: usize) Uni[Array[T]]
    ReadRawIntrinsic,      // readRaw[T](p: *T) T
    WriteRawIntrinsic,      // writeRaw[T](p: *T, value: T)
    MoveRawIntrinsic,       // moveRaw[T](to: *T, from: *T, count: usize)
    MoveRawIntoIntrinsic,   // moveRawInto[T](to: *T, from: *T, count: usize)
    PrefetchIntrinsic,      // prefetch[T](p: *T)
    SpinHintIntrinsic,      // spinHint()
    ForgetIntrinsic,        // forget[T](value: T)
    TypeRecordIntrinsic,    // typeRecord[T]() *TypeRecord
    HoldsTracedIntrinsic,   // holdsTraced[T]() bool
    TraceIntrinsic,         // trace[T](p: *T, mode: u32)
    TraceRootsIntrinsic,    // traceRoots(mode: u32)
    // The atomic operations: each takes its ordering as a constant MemOrder,
    // read at the call (intrinsicCallOrders), not from its instance
    AtomicLoadIntrinsic,    // atomicLoad[T](p: *T, order: MemOrder) T
    AtomicStoreIntrinsic,   // atomicStore[T](p: *T, value: T, order: MemOrder)
    AtomicSwapIntrinsic,    // atomicSwap[T](p: *T, value: T, order: MemOrder) T
    AtomicAddIntrinsic,     // atomicAdd[T](p: *T, value: T, order: MemOrder) T
    AtomicSubIntrinsic,     // atomicSub[T](p: *T, value: T, order: MemOrder) T
    AtomicAndIntrinsic,     // atomicAnd[T](p: *T, value: T, order: MemOrder) T
    AtomicOrIntrinsic,      // atomicOr[T](p: *T, value: T, order: MemOrder) T
    AtomicXorIntrinsic,     // atomicXor[T](p: *T, value: T, order: MemOrder) T
    AtomicMinIntrinsic,     // atomicMin[T](p: *T, value: T, order: MemOrder) T: signed for a signed T
    AtomicMaxIntrinsic,     // atomicMax[T](p: *T, value: T, order: MemOrder) T: signed for a signed T
    AtomicCompareSwapIntrinsic, // atomicCompareSwap[T](p: *T, expected: T, desired: T, success: MemOrder, failure: MemOrder) T, bool
    // Where the call is written: its source file's name, and its line. Written
    // as a parameter's default value, where each call taking the default is
    // (fnCallFinalizeArgs), which is how 'panic' reports its caller
    SrcFileIntrinsic,       // srcFile() &str
    SrcLineIntrinsic,       // srcLine() u32
    // An integer's bits. Each is also a method of every integer type
    // (corenumber.c), its node carrying that type as its typearg, which is how
    // 'x.leadingZeros()' reaches the same registry entry 'mem.leadingZeros(x)'
    // does. A count of the bits of 0 is defined: the width
    CountOnesIntrinsic,     // countOnes[T](x: T) u32
    LeadingZerosIntrinsic,  // leadingZeros[T](x: T) u32
    TrailingZerosIntrinsic, // trailingZeros[T](x: T) u32
    // The amount taken modulo the width
    RotateLeftIntrinsic,    // rotateLeft[T](x: T, n: u32) T
    RotateRightIntrinsic,   // rotateRight[T](x: T, n: u32) T
    ShlMaskedIntrinsic,     // shlMasked[T](x: T, n: u32) T
    ShrMaskedIntrinsic,     // shrMasked[T](x: T, n: u32) T: arithmetic for a signed T
    // A GPU workgroup's barriers: every invocation of the workgroup waits there,
    // and what each wrote before it to the workgroup's memory, or to the storage
    // buffers, every other reads after it. The CPU runs a kernel one invocation
    // at a time, so there each is nothing (genllvm/genlgpusync.c)
    WorkgroupBarrierIntrinsic,  // workgroupBarrier()
    StorageBarrierIntrinsic,    // storageBarrier()
    // Returns its argument, which the optimiser treats as made and used by code
    // it cannot see (a benchmark's guard); an empty asm in the generator
    BlackBoxIntrinsic,          // blackBox[T](v: T) T
    // The 128-bit product of two 64-bit numbers, its two halves xored: the
    // mixing step of the wyhash family, one instruction on a 64-bit target
    MulFoldIntrinsic,           // mulFold(a: u64, b: u64) u64
    // A number's, and a vector's lane by lane: each is also a method of the
    // number types it applies to (corenumber.c) and of a vector of them
    // (vector.c), its node carrying that type, a vector type among them, as its
    // typearg. 'abs' of a signed integer or a float; 'min' and 'max' of an
    // integer or a float, a NaN in either of a float's giving a NaN; 'clamp' of
    // the same, min(max(x, lo), hi); 'floor', 'ceil' and 'round' (half away
    // from zero) of a float; 'fma', x * y + z fused, of a float
    AbsIntrinsic,               // abs[T](x: T) T
    MinIntrinsic,               // min[T](a: T, b: T) T
    MaxIntrinsic,               // max[T](a: T, b: T) T
    FloorIntrinsic,             // floor[T](x: T) T
    CeilIntrinsic,              // ceil[T](x: T) T
    RoundIntrinsic,             // round[T](x: T) T
    FmaIntrinsic,               // fma[T](x: T, y: T, z: T) T
    ClampIntrinsic,             // clamp[T](x: T, lo: T, hi: T) T
    // A float's transcendental and classifying methods (corenumber.c,
    // nbrMathMethods), declared only in C like the float's bit methods, and
    // generated by genlNumberIntrinsic. Each is LLVM's overloaded intrinsic
    // where it has one; 'hypot' and 'cbrt' are the C library's (on a GPU, a formula)
    TanIntrinsic,               // x.tan()
    AsinIntrinsic,              // x.asin()
    AcosIntrinsic,              // x.acos()
    AtanIntrinsic,              // x.atan()
    Atan2Intrinsic,             // y.atan2(x)
    ExpIntrinsic,               // x.exp()
    Exp2Intrinsic,              // x.exp2()
    LnIntrinsic,                // x.ln()
    Log2Intrinsic,              // x.log2()
    Log10Intrinsic,             // x.log10()
    PowIntrinsic,               // x.pow(y)
    PowiIntrinsic,              // x.powi(n: i32)
    HypotIntrinsic,             // x.hypot(y)
    CbrtIntrinsic,              // x.cbrt()
    TruncIntrinsic,             // x.trunc()
    CopysignIntrinsic,          // x.copysign(sign)
    SinhIntrinsic,             // x.sinh()
    CoshIntrinsic,              // x.cosh()
    TanhIntrinsic,              // x.tanh()
    IsNanIntrinsic,             // x.isNaN() bool
    IsInfiniteIntrinsic,        // x.isInfinite() bool
    IsFiniteIntrinsic,          // x.isFinite() bool
    // The x86 SHA-256 instructions, each over a Vector[u32, 4]: two rounds, and
    // the two steps of the message schedule. Only in a function whose '@target'
    // names 'sha' (intrinsicTargetCheck); no fallback body
    Sha256Rnds2Intrinsic,       // sha256rnds2[T](cdgh: T, abef: T, wk: T) T
    Sha256Msg1Intrinsic,        // sha256msg1[T](a: T, b: T) T
    Sha256Msg2Intrinsic,        // sha256msg2[T](a: T, b: T) T
    // The x86 carry-less multiply of one lane of each of two Vector[u64, 2]s,
    // or of each 128-bit part of two Vector[u64, 4]s or [u64, 8]s, the lanes
    // chosen by a constant. Only in a function whose '@target' names the
    // features of that width (intrinsicTargetCheck); no fallback body
    ClmulIntrinsic,             // clmul[T](a: T, b: T, halves: u32) T
    // Whether the processor running the program has a CPU feature, a name
    // from the '@target' list written as a constant string
    CpuHasIntrinsic             // cpuHas(feature: &str) bool
};

// A MemOrder, core's enum of the orderings an atomic operation promises, in the
// order of its variants (the C11 model's, weakest first)
typedef enum {
    OrderRelaxed,
    OrderAcquire,
    OrderRelease,
    OrderAcqRel,
    OrderSeqCst
} MemOrderKind;

// The first kind declared in Cone rather than built in C
#define FirstDeclaredIntrinsic SizeofIntrinsic

// An internal operation (e.g., add).
// Used as an alternative to FnDcl->value = Block within a function declaration.
typedef struct IntrinsicNode {
    INodeHdr;
    INode *typearg;         // A declared generic intrinsic's type parameter: a use of
                            // it in the template, the type argument in an instance.
                            // NULL for every other intrinsic
    int16_t intrinsicFn;
} IntrinsicNode;

// Set by '--intrinsic-fallback': every intrinsic declared with a body uses that
// body, even where the back end lowers it itself, so the bodies can be tested
// against the lowerings (safe-intrinsics.html#fallback, "Fallback bodies")
extern int intrinsicForceFallback;

IntrinsicNode *newIntrinsicNode(int16_t intrinsicFn);
INode *cloneIntrinsicNode(CloneState *cstate, IntrinsicNode *node);
void intrinsicPrint(IntrinsicNode *node);

// An '@intrinsic' declaration, once its signature and body are name resolved:
// check it against the registry, then give it its meaning or its fallback
void intrinsicDclNameRes(FnDclNode *fndcl);

// Type check a declared intrinsic's instance (or a non-generic one): the type
// it acts on must be of the class the registry names
void intrinsicDclTypeCheck(TypeCheckState *pstate, FnDclNode *fndcl);

// Whether a declared intrinsic's name use or instance is in play: a function
// whose value is an IntrinsicNode of a kind declared in Cone
int intrinsicIsDeclared(FnDclNode *fndcl);

// The registry's name for a function that is an intrinsic marked 'trust', else NULL (--report-trust)
char *intrinsicTrustName(FnDclNode *fndcl);

// Whether a type is '*TypeRecord', a pointer to core's type record: the struct
// named TypeRecord that the core package declares, whose constants the
// compiler builds (genlTypeRecord). A template may still hold the '*' as a
// dereference, as it holds '*T' (cloneStarNode), so both are accepted.
int typeRecordIsPtr(INode *type);

// Whether a type is core's Invocation, which a compute entry point may take:
// known by its name and its package, as the type record is
int invocationIsCore(INode *type);

// Whether a declaration is core's Hash trait, or core's Hasher: known by their
// names and their package. The compiler grants Hash to the integers and bool,
// gives them their 'hash' (nbrAddHashMethods) and supplies the 'hash' of a
// struct that declares Hash and writes none (structSupplyHash)
int coreIsHashTrait(INode *dcl);
// Core's Eq trait, known the same way; a struct that declares it and writes no
// '==' is given one (structEqCheck)
int coreIsEqTrait(INode *dcl);
// Core's Clone trait, known the same way; every Copy type meets it by grant
// (genericTypeIs), and a struct that declares it and writes no 'clone' is given
// one (structCloneCheck)
int coreIsCloneTrait(INode *dcl);
// Core's Default trait, known the same way; every number type and bool meet it by
// grant (genericTypeIs): `T()` is 0 or false. A struct that declares it is made by
// `T()` from its fields' defaults or their types' own `T()` (structDefaultCheck)
int coreIsDefaultTrait(INode *dcl);
// Core's Serialize trait and Deserialize[T] (any instance of it), known the same way; every number
// type except char, and bool, meet them by grant (genericTypeIs), their bodies being serializeValue's
// and deserializeValue's number branches. A struct that declares them and writes no body gets the
// trait's default (the record walk)
int coreIsSerializeTrait(INode *dcl);
int coreIsDeserializeTrait(INode *dcl);
// Core's Iterator trait, known by its name and its package; the compiler keeps the
// declaration it met (coreIteratorTrait) to say, of a type that has a `next` and
// does not declare it, that the shared methods come with the declaration
int coreIsIteratorTrait(INode *dcl);
extern INode *coreIteratorTrait;
int coreIsHasher(INode *dcl);
// Core's TextOut, the writer a text send writes into (contents.c), known the same way
int coreIsTextOut(INode *dcl);
// Core's marker trait DebugText, which makes a text sink take its values in the debug form
int coreIsDebugText(INode *dcl);
// Core's Erased struct, '{p *u8, rec: *TypeRecord}': a value known only by its type
// record, which a trace of it calls (genlTraceErased). Known by its name, its two
// fields and its package.
int coreIsErased(INode *dcl);

// Core's TypeRecord struct, once the core package's declaration of
// 'mem.typeRecord' has been checked against the registry; NULL before, or in a
// compile whose core declares none. Generation builds the records of a
// function's roots from it (genlRootFrame), where no declaration names it.
StructNode *typeRecordStruct(void);

// A function declaration, once name resolved: if it is core's 'mem.sliceEq',
// hold it to its signature and remember it for sliceEqFn
void sliceEqDclNameRes(FnDclNode *fndcl);

// Likewise core's 'mem.tupleEq2' to 'mem.tupleEq4', and the one for 'arity'
// elements (NULL if the core found declares none), which '==' on two tuples calls
void tupleEqDclNameRes(FnDclNode *fndcl);
FnDclNode *tupleEqFn(uint32_t arity);

// Core's generic 'mem.sliceEq[T](a: &Array[T], b: &Array[T]) bool', which '==' and '!=' on
// two slices call (fnCallLowerSliceCompare); NULL before core's declaration is
// name resolved, or in a compile whose core declares none
FnDclNode *sliceEqFn(void);

// Likewise core's generic 'mem.arrayHash[A, T](a: &A, h: &uni Hasher)', which a
// '.hash(h)' on a fixed array calls (fnCallLowerArrayHash), and core's Hash trait
void arrayHashDclNameRes(FnDclNode *fndcl);
FnDclNode *arrayHashFn(void);
StructNode *arrayHashTrait(void);

// Core's MemRegion struct, known by its name and its package: a CarriesRegion
// type holds a '*MemRegion'
int coreIsRegion(INode *dcl);

// A function declaration, once name resolved: if it is core's 'heapRegion',
// hold it to its signature and remember it for heapRegionFn
void heapRegionDclNameRes(FnDclNode *fndcl);

// Core's 'fn heapRegion() *MemRegion', which a construction of a CarriesRegion type
// that names no region is handed the result of (typeLitRegionArg); NULL before
// core's declaration is name resolved, or in a compile whose core declares none
FnDclNode *heapRegionFn(void);

// Type check what is left of a declared intrinsic's instance, lowered or not:
// the type an atomic operation acts on must be of the class its entry names.
// Answers 0, having reported it, when it is not, so its fallback body is not
// checked at a type it was never written for. Reported at the outermost place
// that instantiated it, once per place.
int intrinsicClassCheck(FnDclNode *fndcl);

// Is this a type some atomic operation acts on: an integer of 8 to 64 bits,
// bool or a raw pointer?
int intrinsicIsAtomicType(INode *type);

// Check a call to a declared intrinsic once its arguments are coerced and its
// defaults appended: each ordering it takes must be a constant MemOrder, and
// one the operation allows
void intrinsicCallCheck(FnCallNode *call, FnDclNode *fndcl);

// Check a call to a declared intrinsic that needs CPU features ('sha' for the
// SHA-256 ones): the function it is called in must name them in its '@target'
void intrinsicTargetCheck(FnDclNode *incall, FnCallNode *call, FnDclNode *fndcl);

// The CPU features '@target("...")' and 'mem.cpuHas("...")' know, all x86
// ones that 'cpuid' answers, 'fma', 'avx2', 'vpclmulqdq' and 'avx512f' also
// needing the operating system to save the registers they use ('xgetbv')
#define TargetFeatureWords "sse4.1, ssse3, sse4.2, aes, pclmul, sha, fma, avx2, vpclmulqdq and avx512f"

// Is the text (not null ended, len bytes) one of those feature names?
int targetFeatureKnown(char *name, size_t len);

// The atomic intrinsic a call's lowering expands, or NULL: the callee's
// instance holds an IntrinsicNode of an atomic kind
FnDclNode *intrinsicAtomicCallee(FnCallNode *call);

// Does a call expand the declared intrinsic of this kind (WriteRawIntrinsic...)?
int intrinsicCallIs(FnCallNode *call, int16_t kind);

// The orderings a checked call to an atomic intrinsic was given, in the order
// of its parameters: one, or compareSwap's success and failure
void intrinsicCallOrders(FnCallNode *call, FnDclNode *fndcl, MemOrderKind *orders);

// Which of 'srcFile()' and 'srcLine()' a node calls, or 0: SrcFileIntrinsic or
// SrcLineIntrinsic, each answering where the call is written
int intrinsicSrcKind(INode *node);

// Is this a call to 'srcFile()' or 'srcLine()'?
#define intrinsicIsSrcCall(node) (intrinsicSrcKind(node) != 0)

// Is this a parameter's default that answers where a call is: a call to
// 'srcFile()' or 'srcLine()', or one under the cast that makes the text
// 'srcFile()' gives the slice of bytes a parameter declares?
int intrinsicIsSrcDefault(INode *node);

// A copy of a call to 'srcFile()' or 'srcLine()' placed at 'site': a
// parameter's default value, taken by the call 'site', answers where that call is
INode *intrinsicSrcCallAt(INode *call, INode *site);

#endif
