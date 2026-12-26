/** Handling for intrinsic nodes
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"
#include "../../coneopts.h"

#include <stdio.h>
#include <string.h>

int intrinsicForceFallback = 0;

// Create a new intrinsic node
IntrinsicNode *newIntrinsicNode(int16_t intrinsic) {
    IntrinsicNode *intrinsicNode;
    newNode(intrinsicNode, IntrinsicNode, IntrinsicTag);
    intrinsicNode->intrinsicFn = intrinsic;
    intrinsicNode->typearg = NULL;
    return intrinsicNode;
}

// Clone an intrinsic node. A declared generic intrinsic's type parameter use is
// substituted like any other, which is how an instance learns the type it is for
INode *cloneIntrinsicNode(CloneState *cstate, IntrinsicNode *node) {
    IntrinsicNode *newnode = memAllocBlk(sizeof(IntrinsicNode));
    memcpy(newnode, node, sizeof(IntrinsicNode));
    newnode->typearg = cloneNode(cstate, node->typearg);
    return (INode *)newnode;
}

// ---- The registry ------------------------------------------------------------
//
// The definition of record for every intrinsic declared in Cone. Each entry is
// what the name means in Cone's terms: its signature, whether a call is unsafe,
// whether a Cone fallback body may be written, where in the compiler it is
// answered, and whether this back end lowers it itself. The reference manual
// (safe-intrinsics.html) states each one's meaning and edge cases in words, and the
// 'intrinsic' test group pins them. An LLVM name appears nowhere here: the LLVM
// instructions that implement an entry live in genlDeclaredIntrinsic, as one
// implementation of it [Jon 26 Sep: capabilities we would be proud to build in
// the native code generator].

// The shape of one parameter or result, in terms of the one type parameter T
typedef enum {
    ShapeVoid,          // no result
    ShapeUsize,         // usize
    ShapeBool,          // bool
    ShapeT,             // T
    ShapePtrT,          // *T
    ShapeSliceT,        // &Array[T]: a borrowed slice, read only
    ShapeSliceMutT,     // &mut Array[T]: a borrowed slice, writable
    ShapeSliceUniT,     // &uni Array[T]: a borrowed slice, writable and the only way to reach its values
    ShapePtrTypeRecord, // *TypeRecord: core's type record (typeRecordIsPtr)
    ShapeU32,           // u32
    ShapeOrder,         // MemOrder: core's enum of atomic orderings, a constant at each call
    ShapeTBool,         // T, bool: a tuple of the two
    ShapeSliceU8,       // &Array[u8]: a borrowed slice of bytes, read only
    ShapeStr,           // &str: borrowed text, which shares a slice's layout
    ShapeI64,           // i64
    ShapeU64,           // u64
    ShapeUniArrayT      // Uni[Array[T]]: core's unique owner of an array body
} IntrinsicShape;

// The types T may be, where an entry does not take every type with a size. A
// bit each, so an entry names the union it accepts
typedef enum {
    ClassSized = 0,     // any type with a size (intrinsicDclTypeCheck)
    ClassInt = 1,       // an integer type of 8 to 64 bits, usize and isize among them
    ClassBool = 2,      // bool
    ClassPtr = 4,       // a raw pointer, to anything
    ClassFloat = 8,     // f32 or f64
    ClassSigned = 16,   // a signed integer type of 8 to 64 bits (also ClassInt)
    ClassVecU32x4 = 32, // Vector[u32, 4]
    ClassVecU64Parts = 64  // Vector[u64, 2], [u64, 4] or [u64, 8]: 128-bit parts of two u64
} IntrinsicClass;

// Where the compiler answers an intrinsic: every one built so far is answered
// or expanded before a back end would need an instruction of its own for it,
// except moveRaw and moveRawInto, block moves, and the atomic operations
typedef enum {
    PhaseConstant,      // a constant for the target, from the type alone or the build
    PhaseExpansion,     // expanded at the call into operations every back end has
    PhaseOperation      // an operation a back end may do with an instruction of its own
} IntrinsicPhase;

typedef struct IntrinsicSpec {
    char *name;
    int16_t intrinsicFn;
    char *signature;        // As written after 'fn @intrinsic', for diagnostics
    uint8_t ntypeparms;
    uint8_t nparms;
    uint8_t parms[5];       // IntrinsicShape of each parameter
    uint8_t result;         // IntrinsicShape of the result
    uint8_t trust;          // A call can break memory safety, so belongs in 'trust'.
                            // Recorded, not enforced: 'trust' is not built (doc/design/safety.md)
    uint8_t fallback;       // A Cone body may be written, used where there is no lowering
    uint8_t phase;          // IntrinsicPhase
    uint8_t lowered;        // This back end implements it itself
    uint8_t tclass;         // IntrinsicClass: the types T may be, beyond having a size
} IntrinsicSpec;

static IntrinsicSpec intrinsicRegistry[] = {
    {"sizeof", SizeofIntrinsic, "sizeof[T]() usize",
        1, 0, {0}, ShapeUsize, 0, 0, PhaseConstant, 1},
    {"alignof", AlignofIntrinsic, "alignof[T]() usize",
        1, 0, {0}, ShapeUsize, 0, 0, PhaseConstant, 1},
    {"needsFinal", NeedsFinalIntrinsic, "needsFinal[T]() bool",
        1, 0, {0}, ShapeBool, 0, 0, PhaseConstant, 1},
    {"finalize", FinalizeIntrinsic, "finalize[T](p: *T)",
        1, 1, {ShapePtrT}, ShapeVoid, 1, 0, PhaseExpansion, 1},
    {"sliceFromParts", SliceFromPartsIntrinsic, "sliceFromParts[T](p: *T, len: usize) &Array[T]",
        1, 2, {ShapePtrT, ShapeUsize}, ShapeSliceT, 1, 0, PhaseExpansion, 1},
    {"sliceFromPartsMut", SliceFromPartsMutIntrinsic, "sliceFromPartsMut[T](p: *T, len: usize) &mut Array[T]",
        1, 2, {ShapePtrT, ShapeUsize}, ShapeSliceMutT, 1, 0, PhaseExpansion, 1},
    {"sliceFromPartsUni", SliceFromPartsUniIntrinsic, "sliceFromPartsUni[T](p: *T, len: usize) &uni Array[T]",
        1, 2, {ShapePtrT, ShapeUsize}, ShapeSliceUniT, 1, 0, PhaseExpansion, 1},
    // The same two words as an owner, which 'as' will not make from the slice
    {"uniArrayFromParts", UniArrayFromPartsIntrinsic, "uniArrayFromParts[T](p: *T, n: usize) Uni[Array[T]]",
        1, 2, {ShapePtrT, ShapeUsize}, ShapeUniArrayT, 1, 0, PhaseExpansion, 1},
    {"readRaw", ReadRawIntrinsic, "readRaw[T](p: *T) T",
        1, 1, {ShapePtrT}, ShapeT, 1, 1, PhaseExpansion, 1},
    {"writeRaw", WriteRawIntrinsic, "writeRaw[T](p: *T, value: T)",
        1, 2, {ShapePtrT, ShapeT}, ShapeVoid, 1, 0, PhaseExpansion, 1},
    {"moveRaw", MoveRawIntrinsic, "moveRaw[T](to: *T, from: *T, count: usize)",
        1, 3, {ShapePtrT, ShapePtrT, ShapeUsize}, ShapeVoid, 1, 1, PhaseOperation, 1},
    {"moveRawInto", MoveRawIntoIntrinsic, "moveRawInto[T](to: *T, from: *T, count: usize)",
        1, 3, {ShapePtrT, ShapePtrT, ShapeUsize}, ShapeVoid, 1, 1, PhaseOperation, 1},
    {"prefetch", PrefetchIntrinsic, "prefetch[T](p: *T)",
        1, 1, {ShapePtrT}, ShapeVoid, 1, 1, PhaseOperation, 1},
    // A hint to the processor that a loop is spinning (x86 pause, AArch64
    // yield), nothing where the target has none
    {"spinHint", SpinHintIntrinsic, "spinHint()",
        0, 0, {0}, ShapeVoid, 0, 1, PhaseOperation, 1},
    {"forget", ForgetIntrinsic, "forget[T](value: T)",
        1, 1, {ShapeT}, ShapeVoid, 0, 0, PhaseExpansion, 1},
    {"typeRecord", TypeRecordIntrinsic, "typeRecord[T]() *TypeRecord",
        1, 0, {0}, ShapePtrTypeRecord, 0, 0, PhaseConstant, 1},
    {"holdsTraced", HoldsTracedIntrinsic, "holdsTraced[T]() bool",
        1, 0, {0}, ShapeBool, 0, 0, PhaseConstant, 1},
    {"trace", TraceIntrinsic, "trace[T](p: *T, mode: u32)",
        1, 2, {ShapePtrT, ShapeU32}, ShapeVoid, 1, 0, PhaseExpansion, 1},
    {"traceRoots", TraceRootsIntrinsic, "traceRoots(mode: u32)",
        0, 1, {ShapeU32}, ShapeVoid, 0, 0, PhaseExpansion, 1},
    // The atomic operations, an instruction each: T is held to what a target
    // does indivisibly without a lock
    {"atomicLoad", AtomicLoadIntrinsic, "atomicLoad[T](p: *T, order: MemOrder) T",
        1, 2, {ShapePtrT, ShapeOrder}, ShapeT, 1, 1, PhaseOperation, 1, ClassInt | ClassBool | ClassPtr},
    {"atomicStore", AtomicStoreIntrinsic, "atomicStore[T](p: *T, value: T, order: MemOrder)",
        1, 3, {ShapePtrT, ShapeT, ShapeOrder}, ShapeVoid, 1, 1, PhaseOperation, 1, ClassInt | ClassBool | ClassPtr},
    {"atomicSwap", AtomicSwapIntrinsic, "atomicSwap[T](p: *T, value: T, order: MemOrder) T",
        1, 3, {ShapePtrT, ShapeT, ShapeOrder}, ShapeT, 1, 1, PhaseOperation, 1, ClassInt | ClassBool | ClassPtr},
    {"atomicAdd", AtomicAddIntrinsic, "atomicAdd[T](p: *T, value: T, order: MemOrder) T",
        1, 3, {ShapePtrT, ShapeT, ShapeOrder}, ShapeT, 1, 1, PhaseOperation, 1, ClassInt},
    {"atomicSub", AtomicSubIntrinsic, "atomicSub[T](p: *T, value: T, order: MemOrder) T",
        1, 3, {ShapePtrT, ShapeT, ShapeOrder}, ShapeT, 1, 1, PhaseOperation, 1, ClassInt},
    {"atomicAnd", AtomicAndIntrinsic, "atomicAnd[T](p: *T, value: T, order: MemOrder) T",
        1, 3, {ShapePtrT, ShapeT, ShapeOrder}, ShapeT, 1, 1, PhaseOperation, 1, ClassInt | ClassBool},
    {"atomicOr", AtomicOrIntrinsic, "atomicOr[T](p: *T, value: T, order: MemOrder) T",
        1, 3, {ShapePtrT, ShapeT, ShapeOrder}, ShapeT, 1, 1, PhaseOperation, 1, ClassInt | ClassBool},
    {"atomicXor", AtomicXorIntrinsic, "atomicXor[T](p: *T, value: T, order: MemOrder) T",
        1, 3, {ShapePtrT, ShapeT, ShapeOrder}, ShapeT, 1, 1, PhaseOperation, 1, ClassInt | ClassBool},
    {"atomicMin", AtomicMinIntrinsic, "atomicMin[T](p: *T, value: T, order: MemOrder) T",
        1, 3, {ShapePtrT, ShapeT, ShapeOrder}, ShapeT, 1, 1, PhaseOperation, 1, ClassInt},
    {"atomicMax", AtomicMaxIntrinsic, "atomicMax[T](p: *T, value: T, order: MemOrder) T",
        1, 3, {ShapePtrT, ShapeT, ShapeOrder}, ShapeT, 1, 1, PhaseOperation, 1, ClassInt},
    {"atomicCompareSwap", AtomicCompareSwapIntrinsic,
        "atomicCompareSwap[T](p: *T, expected: T, desired: T, success: MemOrder, failure: MemOrder) T, bool",
        1, 5, {ShapePtrT, ShapeT, ShapeT, ShapeOrder, ShapeOrder}, ShapeTBool, 1, 1, PhaseOperation, 1,
        ClassInt | ClassBool | ClassPtr},
    // Where the call is: a constant at each call, and for a default value at
    // each call taking it (intrinsicSrcCallAt)
    {"srcFile", SrcFileIntrinsic, "srcFile() &str",
        0, 0, {0}, ShapeStr, 0, 0, PhaseExpansion, 1},
    {"srcLine", SrcLineIntrinsic, "srcLine() u32",
        0, 0, {0}, ShapeU32, 0, 0, PhaseExpansion, 1},
    // An integer's bits, each also a method of every integer type. A count is
    // defined for 0, as the width; an amount is taken modulo the width
    {"countOnes", CountOnesIntrinsic, "countOnes[T](x: T) u32",
        1, 1, {ShapeT}, ShapeU32, 0, 1, PhaseOperation, 1, ClassInt},
    {"leadingZeros", LeadingZerosIntrinsic, "leadingZeros[T](x: T) u32",
        1, 1, {ShapeT}, ShapeU32, 0, 1, PhaseOperation, 1, ClassInt},
    {"trailingZeros", TrailingZerosIntrinsic, "trailingZeros[T](x: T) u32",
        1, 1, {ShapeT}, ShapeU32, 0, 1, PhaseOperation, 1, ClassInt},
    {"rotateLeft", RotateLeftIntrinsic, "rotateLeft[T](x: T, n: u32) T",
        1, 2, {ShapeT, ShapeU32}, ShapeT, 0, 1, PhaseOperation, 1, ClassInt},
    {"rotateRight", RotateRightIntrinsic, "rotateRight[T](x: T, n: u32) T",
        1, 2, {ShapeT, ShapeU32}, ShapeT, 0, 1, PhaseOperation, 1, ClassInt},
    {"shlMasked", ShlMaskedIntrinsic, "shlMasked[T](x: T, n: u32) T",
        1, 2, {ShapeT, ShapeU32}, ShapeT, 0, 1, PhaseOperation, 1, ClassInt},
    {"shrMasked", ShrMaskedIntrinsic, "shrMasked[T](x: T, n: u32) T",
        1, 2, {ShapeT, ShapeU32}, ShapeT, 0, 1, PhaseOperation, 1, ClassInt},
    // A GPU workgroup's barriers, an instruction each there and nothing on the
    // CPU, which runs one invocation at a time: the empty fallback
    {"workgroupBarrier", WorkgroupBarrierIntrinsic, "workgroupBarrier()",
        0, 0, {0}, ShapeVoid, 0, 1, PhaseOperation, 1},
    {"storageBarrier", StorageBarrierIntrinsic, "storageBarrier()",
        0, 0, {0}, ShapeVoid, 0, 1, PhaseOperation, 1},
    // A value the optimiser can assume nothing about: the compiler's own empty
    // asm over a stack slot holding it (genlexpr.c). The fallback returns it
    {"blackBox", BlackBoxIntrinsic, "blackBox[T](v: T) T",
        1, 1, {ShapeT}, ShapeT, 0, 1, PhaseOperation, 1},
    // The full 128-bit product of a and b, its high and low halves xored: wyhash's
    // mixing step. The fallback body works in 32-bit halves
    {"mulFold", MulFoldIntrinsic, "mulFold(a: u64, b: u64) u64",
        0, 2, {ShapeU64, ShapeU64}, ShapeU64, 0, 1, PhaseOperation, 1},
    // A number's, each also a method of the number types it applies to and, lane
    // by lane, of a vector of them. No fallback body: nothing in Cone rounds a float
    {"abs", AbsIntrinsic, "abs[T](x: T) T",
        1, 1, {ShapeT}, ShapeT, 0, 0, PhaseOperation, 1, ClassSigned | ClassFloat},
    {"min", MinIntrinsic, "min[T](a: T, b: T) T",
        1, 2, {ShapeT, ShapeT}, ShapeT, 0, 0, PhaseOperation, 1, ClassInt | ClassFloat},
    {"max", MaxIntrinsic, "max[T](a: T, b: T) T",
        1, 2, {ShapeT, ShapeT}, ShapeT, 0, 0, PhaseOperation, 1, ClassInt | ClassFloat},
    {"floor", FloorIntrinsic, "floor[T](x: T) T",
        1, 1, {ShapeT}, ShapeT, 0, 0, PhaseOperation, 1, ClassFloat},
    {"ceil", CeilIntrinsic, "ceil[T](x: T) T",
        1, 1, {ShapeT}, ShapeT, 0, 0, PhaseOperation, 1, ClassFloat},
    {"round", RoundIntrinsic, "round[T](x: T) T",
        1, 1, {ShapeT}, ShapeT, 0, 0, PhaseOperation, 1, ClassFloat},
    {"fma", FmaIntrinsic, "fma[T](x: T, y: T, z: T) T",
        1, 3, {ShapeT, ShapeT, ShapeT}, ShapeT, 0, 0, PhaseOperation, 1, ClassFloat},
    {"clamp", ClampIntrinsic, "clamp[T](x: T, lo: T, hi: T) T",
        1, 3, {ShapeT, ShapeT, ShapeT}, ShapeT, 0, 0, PhaseOperation, 1, ClassInt | ClassFloat},
    // The x86 SHA-256 instructions over a Vector[u32, 4], callable only in a
    // function whose '@target' names 'sha' (intrinsicTargetCheck). No fallback body
    {"sha256rnds2", Sha256Rnds2Intrinsic, "sha256rnds2[T](cdgh: T, abef: T, wk: T) T",
        1, 3, {ShapeT, ShapeT, ShapeT}, ShapeT, 0, 0, PhaseOperation, 1, ClassVecU32x4},
    {"sha256msg1", Sha256Msg1Intrinsic, "sha256msg1[T](a: T, b: T) T",
        1, 2, {ShapeT, ShapeT}, ShapeT, 0, 0, PhaseOperation, 1, ClassVecU32x4},
    {"sha256msg2", Sha256Msg2Intrinsic, "sha256msg2[T](a: T, b: T) T",
        1, 2, {ShapeT, ShapeT}, ShapeT, 0, 0, PhaseOperation, 1, ClassVecU32x4},
    // The x86 carry-less multiply over a Vector[u64, 2], [u64, 4] or [u64, 8],
    // the same product in each 128-bit part, callable only in a function whose
    // '@target' names the features of that width (intrinsicTargetCheck).
    // 'halves' is the instruction's immediate, a constant (intrinsicCallCheck).
    // No fallback body
    {"clmul", ClmulIntrinsic, "clmul[T](a: T, b: T, halves: u32) T",
        1, 3, {ShapeT, ShapeT, ShapeU32}, ShapeT, 0, 0, PhaseOperation, 1, ClassVecU64Parts},
    // Whether the processor has a CPU feature, named by a constant string
    // from '@target''s list; false where the target has none. No fallback body
    {"cpuHas", CpuHasIntrinsic, "cpuHas(feature: &str) bool",
        0, 1, {ShapeStr}, ShapeBool, 0, 0, PhaseOperation, 1},
};

#define IntrinsicCount (sizeof(intrinsicRegistry) / sizeof(IntrinsicSpec))

static IntrinsicSpec *intrinsicFind(Name *name) {
    for (size_t i = 0; i < IntrinsicCount; ++i) {
        if (strcmp(intrinsicRegistry[i].name, &name->namestr) == 0)
            return &intrinsicRegistry[i];
    }
    return NULL;
}

static IntrinsicSpec *intrinsicFindKind(int16_t intrinsicFn) {
    for (size_t i = 0; i < IntrinsicCount; ++i) {
        if (intrinsicRegistry[i].intrinsicFn == intrinsicFn)
            return &intrinsicRegistry[i];
    }
    return NULL;
}

char *intrinsicTrustName(FnDclNode *fndcl) {
    if (fndcl->value == NULL || fndcl->value->tag != IntrinsicTag)
        return NULL;
    IntrinsicSpec *spec = intrinsicFindKind(((IntrinsicNode *)fndcl->value)->intrinsicFn);
    return spec && spec->trust ? spec->name : NULL;
}

// Serialize an intrinsic node
void intrinsicPrint(IntrinsicNode *node) {
    IntrinsicSpec *spec = intrinsicFindKind(node->intrinsicFn);
    if (spec)
        inodeFprint("intrinsic %s", spec->name);
    else
        inodeFprint("intrinsic %d", (int)node->intrinsicFn);
    if (node->typearg) {
        inodeFprint("[");
        inodePrintNode(node->typearg);
        inodeFprint("]");
    }
}

// Whether a declared type is a use of the type parameter 'tparm'
static int intrinsicIsTParm(INode *type, INode *tparm) {
    return tparm != NULL && type != NULL && isNameUseNode(type) && ((NameUseNode *)type)->dclnode == tparm;
}

static int memOrderIs(INode *type);
static int intrinsicModuleIsCore(INode *owner);

// Whether a name-resolved declared type has the registry's shape
static int intrinsicShapeIs(INode *type, IntrinsicShape shape, INode *tparm) {
    if (type == NULL)
        return 0;
    switch (shape) {
    case ShapeT:
        return intrinsicIsTParm(type, tparm);
    case ShapePtrT:
        // In a template '*T' is held as a dereference, since a type parameter
        // is not yet a type; cloning makes it a pointer (cloneStarNode)
        return (type->tag == PtrTag || type->tag == DerefTag)
            && intrinsicIsTParm(((StarNode *)type)->vtexp, tparm);
    case ShapeSliceT:
    case ShapeSliceMutT:
    case ShapeSliceUniT: {
        // Held as a borrow in a template for the same reason (cloneRefNode)
        if (type->tag != ArrayRefTag && type->tag != ArrayBorrowTag)
            return 0;
        RefNode *ref = (RefNode *)type;
        if (ref->region != borrowRef || !intrinsicIsTParm(ref->vtexp, tparm))
            return 0;
        // An unwritten permission is a borrowed reference's default, 'ro'
        INode *perm = ref->perm == unknownType ? (INode *)roPerm : itypeGetTypeDcl(ref->perm);
        return perm == (INode *)(shape == ShapeSliceT ? roPerm : shape == ShapeSliceMutT ? mutPerm : uniPerm);
    }
    case ShapeSliceU8: {
        if (type->tag != ArrayRefTag && type->tag != ArrayBorrowTag)
            return 0;
        RefNode *ref = (RefNode *)type;
        INode *perm = ref->perm == unknownType ? (INode *)roPerm : itypeGetTypeDcl(ref->perm);
        return ref->region == borrowRef && perm == (INode *)roPerm
            && isTypeNode(ref->vtexp) && itypeGetTypeDcl(ref->vtexp) == (INode *)u8Type;
    }
    case ShapeStr: {
        // Text is read only: an unwritten permission is its default
        if (type->tag != RefTag)
            return 0;
        RefNode *ref = (RefNode *)type;
        INode *perm = ref->perm == unknownType ? (INode *)immPerm : itypeGetTypeDcl(ref->perm);
        if (ref->region != borrowRef || !(perm == (INode *)immPerm || perm == (INode *)roPerm)
            || !isTypeNode(ref->vtexp))
            return 0;
        // The compiler's 'str', or core's own declaration of it that the
        // generator's self-check parses beside the program
        INode *body = itypeGetTypeDcl(ref->vtexp);
        return body == (INode *)strTypeDcl
            || (body->tag == StructTag && ((StructNode *)body)->namesym == strTypeName
                && intrinsicModuleIsCore(((StructNode *)body)->dclinfo.owner));
    }
    case ShapeUniArrayT: {
        // 'Uni[Array[T]]' is a call node until type check lowers it into the
        // owner it names. No permission is written: a unique owner's is 'uni'
        if (type->tag != FnCallTag)
            return 0;
        FnCallNode *owner = (FnCallNode *)type;
        INode *region = itypeManagedRefRegion(type);
        if (region == NULL || strcmp(&((StructNode *)region)->namesym->namestr, "Uni") != 0
            || !intrinsicModuleIsCore(((StructNode *)region)->dclinfo.owner)
            || owner->args == NULL || owner->args->used != 1 || nodesGet(owner->args, 0)->tag != FnCallTag)
            return 0;
        FnCallNode *body = (FnCallNode *)nodesGet(owner->args, 0);
        return (body->flags & FlagIndex) && body->methfld == NULL && isNameUseNode(body->objfn)
            && stdlibIsArrayBody(nameUseGetDcl((NameUseNode *)body->objfn))
            && body->args != NULL && body->args->used == 1
            && intrinsicIsTParm(nodesGet(body->args, 0), tparm);
    }
    case ShapePtrTypeRecord:
        return typeRecordIsPtr(type);
    case ShapeOrder:
        return memOrderIs(type);
    case ShapeTBool: {
        if (type->tag != TTupleTag && type->tag != TupleTag)
            return 0;
        Nodes *elems = ((TupleNode *)type)->elems;
        return elems->used == 2 && intrinsicShapeIs(nodesGet(elems, 0), ShapeT, tparm)
            && intrinsicShapeIs(nodesGet(elems, 1), ShapeBool, tparm);
    }
    default:
        break;
    }
    if (intrinsicIsTParm(type, tparm))
        return 0;
    INode *dcl = itypeGetTypeDcl(type);
    switch (shape) {
    case ShapeVoid:  return dcl->tag == VoidTag;
    case ShapeUsize: return dcl == (INode *)usizeType;
    case ShapeU32:   return dcl == (INode *)u32Type;
    case ShapeI64:   return dcl == (INode *)i64Type;
    case ShapeU64:   return dcl == (INode *)u64Type;
    case ShapeBool:  return dcl == (INode *)boolType;
    default:         return 0;
    }
}

// Whether a name-resolved declaration's signature is the registry's
static int intrinsicSigMatches(FnDclNode *fndcl, IntrinsicSpec *spec) {
    Nodes *tparms = fndcl->genericinfo ? fndcl->genericinfo->parms : NULL;
    if ((tparms ? tparms->used : 0) != spec->ntypeparms)
        return 0;
    INode *tparm = tparms ? nodesGet(tparms, 0) : NULL;
    FnSigNode *sig = (FnSigNode *)fndcl->vtype;
    if (sig == NULL || sig->tag != FnSigTag || sig->parms->used != spec->nparms)
        return 0;
    for (uint32_t i = 0; i < spec->nparms; ++i) {
        VarDclNode *parm = (VarDclNode *)nodesGet(sig->parms, i);
        // A default value would give a call a way to leave out what the meaning needs
        if (parm->value != NULL || !intrinsicShapeIs(parm->vtype, spec->parms[i], tparm))
            return 0;
    }
    return intrinsicShapeIs(sig->rettype, spec->result, tparm);
}

// Whether a declaration is a function of the core package: of its root module
// or a submodule of it at any depth, or a function (not a method: it takes no
// 'self') of a plain struct one of them declares. The struct is how core names
// its intrinsics through one name, 'mem', while a submodule of core cannot be
// reached from outside it (safe-intrinsics.html). A generic type's or a trait's is
// refused: it would be cloned into each instance or implementer. The root is
// the module with no owner, as an imported package's and a compile's root are
static int intrinsicModuleIsCore(INode *owner) {
    if (owner == NULL || owner->tag != ModuleTag)
        return 0;
    ModuleNode *mod = (ModuleNode *)owner;
    while (mod->dclinfo.owner && mod->dclinfo.owner->tag == ModuleTag)
        mod = (ModuleNode *)mod->dclinfo.owner;
    return mod->dclinfo.owner == NULL && mod->namesym != NULL
        && strcmp(&mod->namesym->namestr, "core") == 0;
}

static int intrinsicInCore(FnDclNode *fndcl) {
    INode *owner = fndcl->dclinfo.owner;
    if (owner && owner->tag == StructTag) {
        StructNode *type = (StructNode *)owner;
        if (type->genericinfo || (type->flags & TraitType) || (fndcl->flags & FlagMethFld))
            return 0;
        owner = type->dclinfo.owner;
    }
    return intrinsicModuleIsCore(owner);
}

// The type record is known by its name and its package, as the intrinsics are:
// what the compiler puts in one (genlTypeRecord) is the layout core declares,
// which the compiler holds it to when it builds the first one. A struct of
// another module named TypeRecord is an ordinary struct.
static StructNode *typeRecordPointee(INode *type) {
    if (type == NULL)
        return NULL;
    INode *ptr = type->tag == DerefTag || !isTypeNode(type) ? type : itypeGetTypeDcl(type);
    if (ptr->tag != PtrTag && ptr->tag != DerefTag)
        return NULL;
    INode *vtexp = ((StarNode *)ptr)->vtexp;
    if (vtexp == NULL)
        return NULL;
    // An unresolved name, or one a template still holds as an expression
    INode *rec = isNameUseNode(vtexp) ? nameUseGetDcl((NameUseNode *)vtexp) : vtexp;
    if (rec == NULL || rec->tag != StructTag)
        return NULL;
    StructNode *strnode = (StructNode *)rec;
    if (strnode->namesym != NULL && strcmp(&strnode->namesym->namestr, "TypeRecord") == 0
        && strnode->genericinfo == NULL && intrinsicModuleIsCore(strnode->dclinfo.owner))
        return strnode;
    return NULL;
}

int typeRecordIsPtr(INode *type) {
    return typeRecordPointee(type) != NULL;
}

int invocationIsCore(INode *type) {
    INode *dcl = type == NULL ? NULL : itypeGetTypeDcl(type);
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym != NULL && strcmp(&strnode->namesym->namestr, "Invocation") == 0
        && strnode->genericinfo == NULL && !(strnode->flags & (TraitType | EnumType))
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}

// Core's Hash trait and Hasher struct, known by their names and their package as
// the type record is. A trait or struct of another module with the same name is
// an ordinary one
int coreIsHashTrait(INode *dcl) {
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym == hashTraitName && strnode->genericinfo == NULL
        && (strnode->flags & TraitType) && !(strnode->flags & EnumType)
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}

// Core's Eq trait, known as Hash is
int coreIsEqTrait(INode *dcl) {
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym == eqTraitName && strnode->genericinfo == NULL
        && (strnode->flags & TraitType) && !(strnode->flags & EnumType)
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}

// Core's Default trait, known the same way
int coreIsDefaultTrait(INode *dcl) {
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym == defaultTraitName && strnode->genericinfo == NULL
        && (strnode->flags & TraitType) && !(strnode->flags & EnumType)
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}

// Core's Clone trait, known as Hash is
int coreIsCloneTrait(INode *dcl) {
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym == cloneTraitName && strnode->genericinfo == NULL
        && (strnode->flags & TraitType) && !(strnode->flags & EnumType)
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}

// Core's Serialize and Deserialize[T] traits, known as Hash is. Deserialize is generic, so its
// instances ('Deserialize[i32]') are told by name and package alone
int coreIsSerializeTrait(INode *dcl) {
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym == serializeTraitName && strnode->genericinfo == NULL
        && (strnode->flags & TraitType) && !(strnode->flags & EnumType)
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}

int coreIsDeserializeTrait(INode *dcl) {
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym == deserializeTraitName
        && (strnode->flags & TraitType) && !(strnode->flags & EnumType)
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}

INode *coreIteratorTrait = NULL;

int coreIsIteratorTrait(INode *dcl) {
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym == iteratorTraitName && strnode->genericinfo != NULL
        && (strnode->flags & TraitType) && !(strnode->flags & EnumType)
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}

int coreIsErased(INode *dcl) {
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym == erasedName && strnode->genericinfo == NULL
        && !(strnode->flags & (TraitType | EnumType)) && strnode->fields.used == 2
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}

int coreIsHasher(INode *dcl) {
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym == hasherName && strnode->genericinfo == NULL
        && !(strnode->flags & (TraitType | EnumType))
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}

// Core's MemOrder, known by its name and its package as TypeRecord is: the
// enum whose variants name the orderings (MemOrderKind), in that order
static StructNode *memOrderEnum(INode *type) {
    if (type == NULL)
        return NULL;
    INode *dcl = isNameUseNode(type) ? nameUseGetDcl((NameUseNode *)type) : type;
    if (dcl == NULL || dcl->tag != StructTag)
        return NULL;
    StructNode *strnode = (StructNode *)dcl;
    if (strnode->namesym != NULL && strcmp(&strnode->namesym->namestr, "MemOrder") == 0
        && (strnode->flags & HasTagField) && strnode->genericinfo == NULL
        && intrinsicModuleIsCore(strnode->dclinfo.owner))
        return strnode;
    return NULL;
}

static int memOrderIs(INode *type) {
    return memOrderEnum(type) != NULL;
}

// Core's TypeRecord, remembered from the result of core's 'mem.typeRecord'
// declaration as the registry accepts it
static StructNode *typeRecordCore = NULL;

StructNode *typeRecordStruct(void) {
    return typeRecordCore;
}

// Core's 'mem.sliceEq', what '==' on two slices calls (fnCallLowerSliceCompare).
// It is no intrinsic -- its body is the implementation -- but it is known as
// they are, by its name and its package, and held to its one signature so that
// the call the compiler builds is sure to fit it
static FnDclNode *sliceEqCore = NULL;
static IntrinsicSpec sliceEqSpec = {"sliceEq", 0, "sliceEq[T](a: &Array[T], b: &Array[T]) bool",
    1, 2, {ShapeSliceT, ShapeSliceT}, ShapeBool, 0, 1, PhaseExpansion, 0};

void sliceEqDclNameRes(FnDclNode *fndcl) {
    if (fndcl->namesym == NULL || strcmp(&fndcl->namesym->namestr, sliceEqSpec.name) != 0
        || (fndcl->dclinfo.facts & DclIntrinsic) || !intrinsicInCore(fndcl))
        return;
    if (fndcl->value == NULL || !intrinsicSigMatches(fndcl, &sliceEqSpec)) {
        errorMsgNode((INode *)fndcl, ErrorIntrinsicSig,
            "'==' on two slices calls core's 'fn %s', with a body, and this declaration says something else.",
            sliceEqSpec.signature);
        return;
    }
    sliceEqCore = fndcl;
}

FnDclNode *sliceEqFn(void) {
    return sliceEqCore;
}

// Core's 'mem.tupleEq2' to 'mem.tupleEq4', what '==' on two tuples calls
// (fnCallLowerTupleCompare): generic functions with bodies, known by name and
// package as sliceEq is, one for each count of elements
static FnDclNode *tupleEqCore[5] = {NULL, NULL, NULL, NULL, NULL};

void tupleEqDclNameRes(FnDclNode *fndcl) {
    if (fndcl->namesym == NULL || strncmp(&fndcl->namesym->namestr, "tupleEq", 7) != 0)
        return;
    int arity = (&fndcl->namesym->namestr)[7] - '0';
    if (arity < 2 || arity > 4 || (&fndcl->namesym->namestr)[8] != '\0'
        || (fndcl->dclinfo.facts & DclIntrinsic) || !intrinsicInCore(fndcl))
        return;
    if (fndcl->value == NULL || fndcl->genericinfo == NULL) {
        errorMsgNode((INode *)fndcl, ErrorIntrinsicSig,
            "'==' on two tuples calls core's generic 'fn tupleEq%d', with a body, and this declaration says something else.", arity);
        return;
    }
    tupleEqCore[arity] = fndcl;
}

FnDclNode *tupleEqFn(uint32_t arity) {
    return arity < 5 ? tupleEqCore[arity] : NULL;
}

// Core's 'mem.arrayHash', what '.hash(h)' on a fixed array calls
// (fnCallLowerArrayHash), known by name and package as sliceEq is
static FnDclNode *arrayHashCore = NULL;

void arrayHashDclNameRes(FnDclNode *fndcl) {
    if (fndcl->namesym == NULL || strcmp(&fndcl->namesym->namestr, "arrayHash") != 0
        || (fndcl->dclinfo.facts & DclIntrinsic) || !intrinsicInCore(fndcl))
        return;
    if (fndcl->value == NULL || fndcl->genericinfo == NULL) {
        errorMsgNode((INode *)fndcl, ErrorIntrinsicSig,
            "'.hash' on a fixed array calls core's generic 'fn arrayHash', with a body, and this declaration says something else.");
        return;
    }
    arrayHashCore = fndcl;
}

FnDclNode *arrayHashFn(void) {
    return arrayHashCore;
}

// Core's Hash trait, found in the module that holds 'mem'
StructNode *arrayHashTrait(void) {
    if (arrayHashCore == NULL)
        return NULL;
    INode *owner = arrayHashCore->dclinfo.owner;
    if (owner && owner->tag == StructTag)
        owner = ((StructNode *)owner)->dclinfo.owner;
    if (owner == NULL || owner->tag != ModuleTag)
        return NULL;
    INode *trait = namespaceFind(&((ModuleNode *)owner)->namespace, hashTraitName);
    return coreIsHashTrait(trait) ? (StructNode *)trait : NULL;
}

// Core's 'MemRegion', the header every region at run time begins with and the type
// a CarriesRegion type holds a pointer to: known by its name and its package
int coreIsRegion(INode *dcl) {
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym != NULL && strcmp(&strnode->namesym->namestr, "MemRegion") == 0
        && strnode->genericinfo == NULL && !(strnode->flags & (TraitType | EnumType))
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}

// Core's 'heapRegion', the region a construction is handed when it names none:
// an inline function answering the address of the program's one heap region.
// Known by its name and its package, and held to its one signature so that the
// call the compiler builds for a CarriesRegion type's init is sure to fit it
// (typeLitRegionArg)
static FnDclNode *heapRegionCore = NULL;

void heapRegionDclNameRes(FnDclNode *fndcl) {
    if (fndcl->namesym == NULL || strcmp(&fndcl->namesym->namestr, "heapRegion") != 0
        || (fndcl->dclinfo.facts & DclIntrinsic) || !intrinsicInCore(fndcl))
        return;
    FnSigNode *sig = (FnSigNode *)fndcl->vtype;
    if (fndcl->value == NULL || sig == NULL || sig->tag != FnSigTag || sig->parms->used != 0
        || fndcl->genericinfo != NULL) {
        errorMsgNode((INode *)fndcl, ErrorIntrinsicSig,
            "A CarriesRegion type's construction calls core's 'fn heapRegion() *MemRegion', with a body, and this declaration says something else.");
        return;
    }
    heapRegionCore = fndcl;
}

FnDclNode *heapRegionFn(void) {
    return heapRegionCore;
}

// Check an '@intrinsic' declaration against the registry, once its signature
// and any body are name resolved. A declaration that passes gets its meaning:
// its value becomes the IntrinsicNode that generation expands at each call,
// carrying a use of its type parameter for each instance to substitute. One
// whose body is to be used instead -- the back end has no lowering, or
// '--intrinsic-fallback' asked for bodies -- keeps it as an inline function,
// so that it too is expanded where it is called and never has a symbol.
// A declaration that fails is left as written: its compile stops at errors.
void intrinsicDclNameRes(FnDclNode *fndcl) {
    Name *name = fndcl->namesym;
    if (name == NULL)
        return;     // parseFn reported the missing name
    if (!intrinsicInCore(fndcl)) {
        errorMsgNode((INode *)fndcl, ErrorIntrinsicPlace,
            "'@intrinsic' is allowed only on a function of a module of the core package, which is where the compiler's intrinsics are declared.");
        return;
    }
    IntrinsicSpec *spec = intrinsicFind(name);
    if (spec == NULL) {
        errorMsgNode((INode *)fndcl, ErrorIntrinsicName,
            "The compiler defines no intrinsic named %s.", &name->namestr);
        return;
    }
    if (!intrinsicSigMatches(fndcl, spec)) {
        errorMsgNode((INode *)fndcl, ErrorIntrinsicSig,
            "The compiler defines the intrinsic %s as 'fn @intrinsic %s', and this declaration says something else.",
            &name->namestr, spec->signature);
        return;
    }
    int hasbody = fndcl->value != NULL;
    if (hasbody && !spec->fallback) {
        errorMsgNode((INode *)fndcl, ErrorIntrinsicBody,
            "The intrinsic %s has no fallback body: nothing written in Cone can do what it does, so declare it without one.",
            &name->namestr);
        return;
    }
    if (!hasbody && !spec->lowered) {
        errorMsgNode((INode *)fndcl, ErrorIntrinsicBody,
            "This back end has no lowering of its own for the intrinsic %s, so its declaration needs a fallback body in Cone.",
            &name->namestr);
        return;
    }
    if (spec->intrinsicFn == TypeRecordIntrinsic)
        typeRecordCore = typeRecordPointee(((FnSigNode *)fndcl->vtype)->rettype);
    if (hasbody && (intrinsicForceFallback || !spec->lowered)) {
        fndcl->flags |= FlagInline;
        return;
    }
    IntrinsicNode *node = newIntrinsicNode(spec->intrinsicFn);
    inodeLexCopy((INode *)node, (INode *)fndcl);
    if (fndcl->genericinfo)
        node->typearg = newNameUseFromDclNode(nodesGet(fndcl->genericinfo->parms, 0), (INode *)fndcl);
    fndcl->value = (INode *)node;
}

// Type check a declared intrinsic that has its meaning from the registry: an
// instance of a generic one, whose type argument is now concrete, or a
// non-generic one. Every intrinsic built so far acts on a value of its type or
// its layout, so the type must have a size. Reported where the instance was
// asked for, since the declaration in core is not what is wrong.
void intrinsicDclTypeCheck(TypeCheckState *pstate, FnDclNode *fndcl) {
    IntrinsicNode *node = (IntrinsicNode *)fndcl->value;
    if (node->typearg == NULL)
        return;
    if (itypeTypeCheck(pstate, &node->typearg) == 0)
        return;
    INode *nosizeroot;
    char *nosize = itypeNoSizeCause(node->typearg, &nosizeroot);
    if (nosize) {
        INode *where = fndcl->instnode ? fndcl->instnode : (INode *)fndcl;
        errorMsgNode(where, ErrorIntrinsicType,
            "The intrinsic %s needs a type with a size, and %s %s.",
            &fndcl->namesym->namestr, itypeName(nosizeroot), nosize);
        itypeNoSizeExplain(node->typearg);
    }
}

// Whether a function is a declared intrinsic with its meaning from the registry
int intrinsicIsDeclared(FnDclNode *fndcl) {
    return fndcl->value != NULL && fndcl->value->tag == IntrinsicTag
        && ((IntrinsicNode *)fndcl->value)->intrinsicFn >= FirstDeclaredIntrinsic;
}

// ---- Type classes and orderings ---------------------------------------------
//
// Both are asked of a declared intrinsic whether it is lowered or runs its
// fallback body, so '--intrinsic-fallback' refuses what the lowering refuses:
// the class is checked on the instance before its body is (fnDclTypeCheck), and
// the orderings where the call is made (fnCallFinalizeArgs).

// The class bit a type is of, or 0 for none of them
static int intrinsicClassOf(INode *type) {
    INode *dcl = itypeGetTypeDcl(type);
    if (dcl == (INode *)boolType)
        return ClassBool;
    if ((dcl->tag == IntNbrTag || dcl->tag == UintNbrTag) && dcl != (INode *)charType
        && ((NbrNode *)dcl)->bits >= 8 && ((NbrNode *)dcl)->bits <= 64)
        return dcl->tag == IntNbrTag ? ClassInt | ClassSigned : ClassInt;
    if (dcl->tag == FloatNbrTag)
        return ClassFloat;
    if (dcl->tag == PtrTag)
        return ClassPtr;
    if (dcl->tag == VectorTag && vectorLanes(dcl) == 4
        && itypeGetTypeDcl(vectorElemType(dcl)) == (INode *)u32Type)
        return ClassVecU32x4;
    if (dcl->tag == VectorTag && (vectorLanes(dcl) == 2 || vectorLanes(dcl) == 4 || vectorLanes(dcl) == 8)
        && itypeGetTypeDcl(vectorElemType(dcl)) == (INode *)u64Type)
        return ClassVecU64Parts;
    return 0;
}

static char *intrinsicClassWords(int tclass) {
    switch (tclass) {
    case ClassInt:                          return "an integer type of 8 to 64 bits";
    case ClassInt | ClassBool:              return "an integer type of 8 to 64 bits or bool";
    case ClassInt | ClassBool | ClassPtr:   return "an integer type of 8 to 64 bits, bool or a raw pointer";
    case ClassInt | ClassFloat:             return "an integer type of 8 to 64 bits or a float";
    case ClassSigned | ClassFloat:          return "a signed integer type of 8 to 64 bits or a float";
    case ClassFloat:                        return "a float type";
    case ClassVecU32x4:                     return "a Vector[u32, 4]";
    case ClassVecU64Parts:                  return "a Vector[u64, 2], Vector[u64, 4] or Vector[u64, 8]";
    default:                                return "of another class";
    }
}

int intrinsicClassCheck(FnDclNode *fndcl) {
    IntrinsicSpec *spec = fndcl->namesym ? intrinsicFind(fndcl->namesym) : NULL;
    if (spec == NULL || spec->tclass == ClassSized)
        return 1;
    // T is read from the first parameter, a '*T' or a 'T'. A template still
    // holds '*T' as a dereference and 'T' as its parameter, and a declaration
    // the registry refused may say anything: none has an instance's type to judge
    FnSigNode *sig = (FnSigNode *)fndcl->vtype;
    if (sig == NULL || sig->tag != FnSigTag || sig->parms->used != spec->nparms
        || (spec->parms[0] != ShapePtrT && spec->parms[0] != ShapeT))
        return 1;
    INode *type = ((VarDclNode *)nodesGet(sig->parms, 0))->vtype;
    if (spec->parms[0] == ShapePtrT) {
        INode *ptr = itypeGetTypeDcl(type);
        if (ptr->tag != PtrTag)
            return 1;
        type = ((StarNode *)ptr)->vtexp;
    }
    else if (itypeGetTypeDcl(type)->tag == GenVarDclTag)
        return 1;
    if (intrinsicClassOf(type) & spec->tclass)
        return 1;
    // Reported where the program's own source chose the type: an instance
    // called from a generic's instance -- a 'Bump[bool]' whose unconstrained
    // 'add' calls atomicAdd[bool] -- at the outermost place that asked, as a raw
    // placement of a traced reference is (regionTracedRawNote), and once
    // there however many of that instance's calls are refused
    static INode *lastwhere = NULL;
    INode *where = fndcl->instnode ? fndcl->instnode : (INode *)fndcl;
    int nested = 0;
    while (where->instnode != NULL && where->instnode != where) {
        where = where->instnode;
        nested = 1;
    }
    if (where == lastwhere)
        return 0;
    lastwhere = where;
    errorMsgNode(where, ErrorIntrinsicType,
        nested ? "The intrinsic %s acts on a T that is %s, and %s is not one: the generic instance made here calls it."
            : "The intrinsic %s acts on a T that is %s, and %s is not one.",
        &fndcl->namesym->namestr, intrinsicClassWords(spec->tclass),
        itypeGetTypeDcl(type)->tag == PtrTag ? "a raw pointer" : itypeName(type));
    return 0;
}

// Is this a type some atomic operation acts on: an integer of 8 to 64 bits,
// bool or a raw pointer? What an atomic value may hold (structAtomicValueCheck)
int intrinsicIsAtomicType(INode *type) {
    return (intrinsicClassOf(type) & (ClassInt | ClassBool | ClassPtr)) != 0;
}

static char *memOrderNames[] = {"Relaxed", "Acquire", "Release", "AcqRel", "SeqCst"};

// The ordering an argument passed as a MemOrder names, when it is a constant:
// a variant's literal, 'MemOrder.SeqCst', or a const holding one, coerced to
// the enum. Answers 0 for anything else, whose value is known only as it runs
static int intrinsicOrderOf(INode *arg, MemOrderKind *order) {
    for (;;) {
        if (arg->tag == CastTag)
            arg = ((CastNode *)arg)->exp;
        else if (nameUseNames(arg, ConstDclTag))
            arg = ((ConstDclNode *)((NameUseNode *)arg)->dclnode)->value;
        else
            break;
    }
    if (arg == NULL || arg->tag != TypeLitTag)
        return 0;
    INode *variant = itypeGetTypeDcl(((IExpNode *)arg)->vtype);
    if (variant->tag != StructTag || memOrderEnum(((StructNode *)variant)->basetrait) == NULL)
        return 0;
    Name *name = ((StructNode *)variant)->namesym;
    for (int i = OrderRelaxed; i <= OrderSeqCst; ++i) {
        if (strcmp(&name->namestr, memOrderNames[i]) == 0) {
            *order = (MemOrderKind)i;
            return 1;
        }
    }
    return 0;
}

// How strongly an ordering orders what follows a load: a compareSwap that fails
// only loads, and what it promises there may not exceed what success promises
static int memOrderLoadRank(MemOrderKind order) {
    switch (order) {
    case OrderAcquire: case OrderAcqRel: return 1;
    case OrderSeqCst: return 2;
    default: return 0;
    }
}

// The features a declared intrinsic needs the function calling it to have in
// its '@target', into 'need' (at most two); answers how many. mem.clmul's are
// those of the vector it acts on, the instance's type: two lanes are 'pclmul',
// four 'vpclmulqdq', eight that and 'avx512f'
static int intrinsicFeaturesNeeded(int16_t kind, FnDclNode *fndcl, char *need[2]) {
    switch (kind) {
    case Sha256Rnds2Intrinsic: case Sha256Msg1Intrinsic: case Sha256Msg2Intrinsic:
        need[0] = "sha";
        return 1;
    case ClmulIntrinsic: {
        // A type the class check refused has had its error, and asks for nothing
        INode *type = intrinsicIsDeclared(fndcl) ? ((IntrinsicNode *)fndcl->value)->typearg : NULL;
        if (type == NULL || intrinsicClassOf(type) != ClassVecU64Parts)
            return 0;
        uint64_t lanes = vectorLanes(itypeGetTypeDcl(type));
        need[0] = lanes == 2 ? "pclmul" : "vpclmulqdq";
        need[1] = "avx512f";
        return lanes == 8 ? 2 : 1;
    }
    default:
        return 0;
    }
}

// Does the "+a,+b" target string name the feature?
static int targetNames(char *t, char *feature) {
    size_t len = strlen(feature);
    while (t && *t) {
        if (*t == '+' && strncmp(t + 1, feature, len) == 0 && (t[1 + len] == ',' || t[1 + len] == '\0'))
            return 1;
        char *comma = strchr(t, ',');
        t = comma ? comma + 1 : NULL;
    }
    return 0;
}

void intrinsicTargetCheck(FnDclNode *incall, FnCallNode *call, FnDclNode *fndcl) {
    IntrinsicSpec *spec = fndcl->namesym ? intrinsicFind(fndcl->namesym) : NULL;
    if (spec == NULL)
        return;
    char *need[2];
    int nneed = intrinsicFeaturesNeeded(spec->intrinsicFn, fndcl, need);
    char *missing[2];
    int nmissing = 0;
    for (int i = 0; i < nneed; ++i)
        if (!targetNames(incall ? incall->target : NULL, need[i]))
            missing[nmissing++] = need[i];
    if (nmissing == 0)
        return;
    char features[64];
    char written[32];
    char lacks[64];
    if (nneed == 2) {
        snprintf(features, sizeof(features), "'%s' and '%s' CPU features", need[0], need[1]);
        snprintf(written, sizeof(written), "%s,%s", need[0], need[1]);
    }
    else {
        snprintf(features, sizeof(features), "'%s' CPU feature", need[0]);
        snprintf(written, sizeof(written), "%s", need[0]);
    }
    if (nmissing == 2)
        snprintf(lacks, sizeof(lacks), "'%s' or '%s'", missing[0], missing[1]);
    else
        snprintf(lacks, sizeof(lacks), "'%s'", missing[0]);
    errorMsgNode((INode *)call, ErrorTargetNeeded,
        "mem.%s is an instruction of the %s, so it is called only in a function declared '@target(\"%s\")'; this function does not name %s.",
        &fndcl->namesym->namestr, features, written, lacks);
}

static char *targetFeatureNames[] = {"sse4.1", "ssse3", "sse4.2", "aes", "pclmul", "sha", "fma", "avx2", "vpclmulqdq", "avx512f"};

int targetFeatureKnown(char *name, size_t len) {
    for (size_t i = 0; i < sizeof(targetFeatureNames) / sizeof(targetFeatureNames[0]); ++i)
        if (strlen(targetFeatureNames[i]) == len && memcmp(targetFeatureNames[i], name, len) == 0)
            return 1;
    return 0;
}

void intrinsicCallCheck(FnCallNode *call, FnDclNode *fndcl) {
    IntrinsicSpec *spec = fndcl->namesym ? intrinsicFind(fndcl->namesym) : NULL;
    if (spec == NULL || call->args == NULL || call->args->used != spec->nparms)
        return;
    char *name = &fndcl->namesym->namestr;
    // The feature is read where the call is written: a string literal naming one
    if (spec->intrinsicFn == CpuHasIntrinsic) {
        INode *arg = nodesGet(call->args, 0);
        while (arg->tag == CastTag && !(arg->flags & FlagConvert))
            arg = ((CastNode *)arg)->exp;
        if (arg->tag != StringLitTag || !targetFeatureKnown(((SLitNode *)arg)->strlit, ((SLitNode *)arg)->strlen))
            errorMsgNode(nodesGet(call->args, 0), ErrorTargetFeature,
                "mem.cpuHas takes a string literal naming a CPU feature, one of %s.", TargetFeatureWords);
        return;
    }
    // Which halves a carry-less multiply takes is its instruction's immediate:
    // an integer literal, or a const holding one, with bit 0 for a's lane and
    // bit 4 for b's
    if (spec->intrinsicFn == ClmulIntrinsic) {
        INode *arg = nodesGet(call->args, 2);
        for (;;) {
            if (arg->tag == CastTag && !(arg->flags & FlagConvert))
                arg = ((CastNode *)arg)->exp;
            else if (nameUseNames(arg, ConstDclTag))
                arg = ((ConstDclNode *)((NameUseNode *)arg)->dclnode)->value;
            else
                break;
        }
        if (arg == NULL || arg->tag != ULitTag || (((ULitNode *)arg)->uintlit & ~(uint64_t)0x11) != 0)
            errorMsgNode(nodesGet(call->args, 2), ErrorClmulHalves,
                "mem.clmul takes its halves as a constant, 0x00, 0x01, 0x10 or 0x11 (an integer literal or a const holding one): which instruction the call is depends on it.");
        return;
    }
    MemOrderKind orders[2];
    int norders = 0;
    for (uint32_t i = 0; i < spec->nparms; ++i) {
        if (spec->parms[i] != ShapeOrder)
            continue;
        INode *arg = nodesGet(call->args, i);
        if (!intrinsicOrderOf(arg, &orders[norders])) {
            errorMsgNode(arg, ErrorAtomicConst,
                "The ordering mem.%s is given must be a constant, MemOrder.SeqCst[] or a const holding one: which instruction the call is depends on it.",
                name);
            return;
        }
        ++norders;
    }
    if (norders == 0)
        return;
    INode *orderarg = nodesGet(call->args, spec->nparms - norders);
    switch (spec->intrinsicFn) {
    case AtomicLoadIntrinsic:
        if (orders[0] == OrderRelease || orders[0] == OrderAcqRel)
            errorMsgNode(orderarg, ErrorAtomicOrder,
                "A load has nothing to release, so mem.atomicLoad takes Relaxed, Acquire or SeqCst, not %s.",
                memOrderNames[orders[0]]);
        break;
    case AtomicStoreIntrinsic:
        if (orders[0] == OrderAcquire || orders[0] == OrderAcqRel)
            errorMsgNode(orderarg, ErrorAtomicOrder,
                "A store has nothing to acquire, so mem.atomicStore takes Relaxed, Release or SeqCst, not %s.",
                memOrderNames[orders[0]]);
        break;
    case AtomicCompareSwapIntrinsic: {
        INode *failarg = nodesGet(call->args, spec->nparms - 1);
        if (orders[1] == OrderRelease || orders[1] == OrderAcqRel)
            errorMsgNode(failarg, ErrorAtomicOrder,
                "A compareSwap that fails only loads, which has nothing to release, so its failure ordering is Relaxed, Acquire or SeqCst, not %s.",
                memOrderNames[orders[1]]);
        else if (memOrderLoadRank(orders[1]) > memOrderLoadRank(orders[0]))
            errorMsgNode(failarg, ErrorAtomicOrder,
                "The failure ordering of mem.atomicCompareSwap may not be stronger than its success ordering, and %s is stronger than %s.",
                memOrderNames[orders[1]], memOrderNames[orders[0]]);
        break;
    }
    default:
        break;
    }
}

FnDclNode *intrinsicAtomicCallee(FnCallNode *call) {
    INode *callee = call->objfn;
    if (isNameUseNode(callee))
        callee = ((NameUseNode *)callee)->dclnode;
    if (callee == NULL || callee->tag != FnDclTag || !(((FnDclNode *)callee)->dclinfo.facts & DclIntrinsic))
        return NULL;
    FnDclNode *fndcl = (FnDclNode *)callee;
    if (!intrinsicIsDeclared(fndcl))
        return NULL;
    int16_t kind = ((IntrinsicNode *)fndcl->value)->intrinsicFn;
    return kind >= AtomicLoadIntrinsic && kind <= AtomicCompareSwapIntrinsic ? fndcl : NULL;
}

int intrinsicCallIs(FnCallNode *call, int16_t kind) {
    INode *callee = call->objfn;
    if (isNameUseNode(callee))
        callee = ((NameUseNode *)callee)->dclnode;
    if (callee == NULL || callee->tag != FnDclTag || !(((FnDclNode *)callee)->dclinfo.facts & DclIntrinsic))
        return 0;
    FnDclNode *fndcl = (FnDclNode *)callee;
    return intrinsicIsDeclared(fndcl) && ((IntrinsicNode *)fndcl->value)->intrinsicFn == kind;
}

int intrinsicSrcKind(INode *node) {
    if (node == NULL || node->tag != FnCallTag)
        return 0;
    INode *callee = ((FnCallNode *)node)->objfn;
    // Through an alias, as a name core's names are reached by is before type
    // check has bound it: a macro's body is cloned then (cloneFnCallNode)
    if (callee && isNameUseNode(callee))
        callee = nameUseGetDcl((NameUseNode *)callee);
    if (callee == NULL || callee->tag != FnDclTag || !intrinsicIsDeclared((FnDclNode *)callee))
        return 0;
    int16_t kind = ((IntrinsicNode *)((FnDclNode *)callee)->value)->intrinsicFn;
    return kind == SrcFileIntrinsic || kind == SrcLineIntrinsic ? kind : 0;
}

// Is this a parameter's default value that answers where a call is: a call to
// 'srcFile()' or 'srcLine()', or one under the cast that makes the text
// 'srcFile()' gives the slice of bytes a parameter declares
int intrinsicIsSrcDefault(INode *node) {
    while (node && node->tag == CastTag && !(node->flags & FlagConvert))
        node = ((CastNode *)node)->exp;
    return intrinsicSrcKind(node) != 0;
}

// The copy shares the call's function and its (empty) arguments, and has
// been type checked as the default was. Under a cast, the cast is copied too
INode *intrinsicSrcCallAt(INode *call, INode *site) {
    if (call->tag == CastTag) {
        CastNode *cast = memAllocBlk(sizeof(CastNode));
        memcpy(cast, call, sizeof(CastNode));
        cast->exp = intrinsicSrcCallAt(cast->exp, site);
        inodeLexCopy((INode *)cast, site);
        return (INode *)cast;
    }
    FnCallNode *copy = memAllocBlk(sizeof(FnCallNode));
    memcpy(copy, call, sizeof(FnCallNode));
    inodeLexCopy((INode *)copy, site);
    return (INode *)copy;
}

void intrinsicCallOrders(FnCallNode *call, FnDclNode *fndcl, MemOrderKind *orders) {
    IntrinsicSpec *spec = intrinsicFindKind(((IntrinsicNode *)fndcl->value)->intrinsicFn);
    for (uint32_t i = 0; i < spec->nparms; ++i) {
        if (spec->parms[i] == ShapeOrder && !intrinsicOrderOf(nodesGet(call->args, i), orders++))
            errorUnreachable((INode *)call, "an atomic intrinsic's ordering that type check found constant is not");
    }
}

// Core's marker trait DebugText: a text sink that declares it takes its values in the
// debug form (contents.c, textSendDebug)
int coreIsDebugText(INode *dcl) {
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym != NULL && strcmp(&strnode->namesym->namestr, "DebugText") == 0
        && strnode->genericinfo == NULL && (strnode->flags & TraitType)
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}

// Core's TextOut, the writer a value's text is written into, known by its name
// and its package as the Hasher is (contents.c, the text sends)
int coreIsTextOut(INode *dcl) {
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    StructNode *strnode = (StructNode *)dcl;
    return strnode->namesym != NULL && strcmp(&strnode->namesym->namestr, "TextOut") == 0
        && strnode->genericinfo == NULL && !(strnode->flags & (TraitType | EnumType))
        && intrinsicModuleIsCore(strnode->dclinfo.owner);
}
