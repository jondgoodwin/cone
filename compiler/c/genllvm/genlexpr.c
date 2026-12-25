/** Expression generation via LLVM
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir/ir.h"
#include "../parser/lexer.h"
#include "../shared/error.h"
#include "../coneopts.h"
#include "../ir/nametbl.h"
#include "../shared/fileio.h"
#include "genllvm.h"

#include <math.h>
#include <llvm-c/Target.h>
#include <llvm-c/Analysis.h>
#include <llvm-c/BitWriter.h>

#include <stdio.h>
#include <string.h>
#include <assert.h>

LLVMValueRef genlAddr(GenState *gen, INode *lval);
static LLVMValueRef genlExprForLocal(GenState *gen, INode *termnode);
static int genlIsLocalName(INode *lval);

// The Cone type of what genlAddr's address points at, which a load, store or
// GEP through that address is typed by. Read as genlAddr reads its lval: a
// variable's own type, and through a dereference what the reference points at,
// since a dereference the compiler builds itself (a synthesized drop's)
// carries no type of its own.
static INode *genlAddrType(INode *lval) {
    // (a variable named as the one variant it is known to hold is that variant's
    // leading bytes: narrow.h)
    if (isNameUseNode(lval) && isExpNode(lval))
        return (lval->flags & FlagNarrowed) ? ((IExpNode*)lval)->vtype : ((IExpNode*)((NameUseNode *)lval)->dclnode)->vtype;
    if (lval->tag == DerefTag)
        return genlPointee(((IExpNode*)((StarNode *)lval)->vtexp)->vtype);
    return ((IExpNode*)lval)->vtype;
}

// A global's symbol, asked for rather than assumed. genlProgram declares no
// private name of a module this compile does not generate, yet a public inline
// body of that module is generated in each caller, and what it names -- a
// private function, method or global -- is reached from here. Asking declares
// it on first use; a symbol already declared is untouched.
// A 'main' returning nothing is generated returning i32 (genlIsVoidMain), so a
// call or reference reaches it as the function its signature declares.
static LLVMValueRef genlFnSym(GenState *gen, FnDclNode *fndcl) {
    if (fndcl->llvmvar == NULL)
        genlGloFnName(gen, fndcl);
    size_t namelen;
    if (fndcl->llvmvar && LLVMIsAFunction(fndcl->llvmvar)
        && genlIsVoidMain(fndcl, LLVMGetValueName2(fndcl->llvmvar, &namelen)))
        return LLVMConstBitCast(fndcl->llvmvar, LLVMPointerType(genlType(gen, fndcl->vtype), 0));
    return fndcl->llvmvar;
}
// The address of a global, as a Cone reference holds it. On a GPU target a
// global lives in an address space of its own (the target's datalayout puts
// it there: Private in SPIR-V's Vulkan form, CrossWorkgroup in its OpenCL
// form), and every Cone reference is in address space 0, the flat one. So a
// global's address is cast to the flat space where it is taken, and once
// every function is inlined, LLVM's address-space inference gives each use
// the space of its origin back (genpgm). Elsewhere every global is in 0.
static LLVMValueRef genlFlatAddr(GenState *gen, LLVMValueRef global) {
    if (gen->opt->gpu && LLVMGetPointerAddressSpace(LLVMTypeOf(global)) != 0)
        return LLVMConstAddrSpaceCast(global, LLVMPointerTypeInContext(gen->context, 0));
    return global;
}

static GenDeferredNew *genlDeferredFind(GenState *gen, VarDclNode *var);
static void genlDeferredPush(GenState *gen, VarDclNode *var, GenDeferredNew *wait);

static LLVMValueRef genlVarSym(GenState *gen, VarDclNode *var) {
    // An inline function's parameter whose construction waits (genlDeferCall) is
    // used here other than where the function writes it: the construction runs
    // in the parameter's own storage now
    if (gen->deferredcnt) {
        GenDeferredNew *wait = genlDeferredFind(gen, var);
        if (wait) {
            genlNewFill(gen, wait->ctor, wait->initargs, var->llvmvar);
            wait->done = 1;
        }
    }
    if (var->llvmvar == NULL && var->scope == 0)
        genlGloVarName(gen, var);
    // In a parallel each's piece, a variable of the function it is written in is
    // reached through the piece's record
    if (gen->parbody != NULL && var->scope != 0)
        genlParCapture(gen, var);
    return var->llvmvar ? genlFlatAddr(gen, var->llvmvar) : NULL;
}

// Generate one arm's block, along with the jump to endif if its path does not end
// in a jump away, and remember its value and block for the phi (or merge slot) at
// endif. The block's path ended wherever the jump is, the last statement or one
// inside it, such as a plain block ending in a 'return' (genlPathEnded).
static void genlIfArm(GenState *gen, BlockNode *blk, LLVMBasicBlockRef endif, int hasval, LLVMValueRef mergeslot,
                      LLVMValueRef *blkvals, LLVMBasicBlockRef *blks, int *phicnt) {
    LLVMValueRef blkval = genlBlock(gen, blk);
    if (genlPathEnded(gen))
        return;
    if (mergeslot && blkval)
        LLVMBuildStore(gen->builder, blkval, mergeslot);
    LLVMBuildBr(gen->builder, endif);
    // Remember value and block if needed for phi merge
    if (hasval) {
        blkvals[*phicnt] = blkval;
        blks[(*phicnt)++] = LLVMGetInsertBlock(gen->builder);
    }
}

static uint32_t genlIfSwitch(GenState *gen, IfNode *ifnode, LLVMBasicBlockRef endif, int hasval, LLVMValueRef mergeslot,
                             LLVMValueRef *blkvals, LLVMBasicBlockRef *blks, int *phicnt);

// Generate an if statement
LLVMValueRef genlIf(GenState *gen, IfNode *ifnode) {
    LLVMBasicBlockRef endif;
    LLVMBasicBlockRef nextif;
    INode *vtype;
    int i, phicnt, count;
    LLVMValueRef *blkvals;
    LLVMBasicBlockRef *blks;
    INode **nodesp;
    uint32_t cnt;

    // If we are returning a value in each block, set up space for phi info.
    // An 'if' whose every branch is void -- 'if c {f();} else {}', which is
    // what core's 'assertDebug' macro expands to -- has none to merge
    vtype = itypeGetTypeDcl(ifnode->vtype);
    count = ifnode->condblk->used / 2;
    i = phicnt = 0;
    int hasval = vtype != unknownType && vtype->tag != VoidTag;
    LLVMValueRef mergeslot = NULL;
    if (hasval) {
        blkvals = memAllocBlk(count * sizeof(LLVMValueRef));
        blks = memAllocBlk(count * sizeof(LLVMBasicBlockRef));
        mergeslot = genlMergeSlot(gen, vtype);
    }

    endif = genlInsertBlock(gen, "endif");

    // A match on one integer, character or enum's tag whose first arms test it
    // against constants, ranges and variants becomes one 'switch' of those arms; the
    // chain below carries on from the first arm that is not such a test
    uint32_t switched = 0;
    if (ifnode->flags & FlagIfMatch)
        switched = genlIfSwitch(gen, ifnode, endif, hasval, mergeslot, hasval ? blkvals : NULL, hasval ? blks : NULL, &phicnt);

    for (nodesFor(ifnode->condblk, cnt, nodesp)) {
        if ((uint32_t)i < switched) {
            cnt--; nodesp++; i++;
            continue;
        }

        int lastgen = i + 1 >= count;

        // Set up block for next condition (or endif if this is last condition)
        if (!lastgen)
            nextif = LLVMInsertBasicBlockInContext(gen->context, endif, "ifnext");
        else
            nextif = endif;

        // Set up this condition's statement block and then conditionally jump to it or next condition
        LLVMBasicBlockRef ablk;
        if (*nodesp != elseCond) {
            ablk = LLVMInsertBasicBlockInContext(gen->context, nextif, "ifblk");
            // A temporary the condition made dies once it is decided
            uint32_t tempmark = gen->tempcnt;
            LLVMValueRef cond = genlExpr(gen, *nodesp);
            genlTempsEnd(gen, tempmark);
            LLVMBuildCondBr(gen->builder, cond, ablk, nextif);
            LLVMPositionBuilderAtEnd(gen->builder, ablk);
        }

        // Generate this condition's code block, along with jump to endif if block does not end with a return
        genlIfArm(gen, (BlockNode*)*(nodesp + 1), endif, hasval, mergeslot, blkvals, blks, &phicnt);

        LLVMPositionBuilderAtEnd(gen->builder, nextif);
        cnt--; nodesp++; i++;
        if (lastgen)
            break;
    }
    // When the switch took every arm, what generated last falls through to the end
    if (LLVMGetInsertBlock(gen->builder) != endif) {
        LLVMBuildBr(gen->builder, endif);
        LLVMPositionBuilderAtEnd(gen->builder, endif);
    }

    // Merge point at end of if. Create merged phi value if needed.
    if (phicnt && mergeslot)
        return LLVMBuildLoad2(gen->builder, genlType(gen, vtype), mergeslot, "ifval");
    if (phicnt) {
        LLVMValueRef phi = LLVMBuildPhi(gen->builder, genlType(gen, vtype), "ifval");
        LLVMAddIncoming(phi, blkvals, blks, phicnt);
        return phi;
    }
    // Every path jumped away -- each ended in a 'return' or a call that does
    // not return -- so nothing reaches here, and what it is given is never used
    if (vtype != unknownType && vtype->tag != VoidTag)
        return LLVMGetUndef(genlType(gen, vtype));

    return NULL;
}

// Obtain value ref for a specific named intrinsic function
LLVMValueRef genlGetIntrinsicFn(GenState *gen, char *fnname, NameUseNode *fnuse) {
    LLVMValueRef fn = LLVMGetNamedFunction(gen->module, fnname);
    if (!fn)
        fn = LLVMAddFunction(gen->module, fnname, genlType(gen, iexpGetTypeDcl((INode*)fnuse->dclnode)));
    return fn;
}

// Call a specific named intrinsic function
static LLVMValueRef genlCallIntrinsicFn(GenState *gen, char *fnname, NameUseNode *fnuse, LLVMValueRef *fnargs, uint32_t fnargcnt) {
    LLVMValueRef fn = genlGetIntrinsicFn(gen, fnname, fnuse);
    return LLVMBuildCall2(gen->builder, LLVMGlobalGetValueType(fn), fn, fnargs, fnargcnt, "");
}

// Generate a function call, including special intrinsics (Internal version)
// Where the discriminant sits in the enum this comparison method belongs to.
// Taken from the method's own first parameter rather than assumed to be zero,
// because an enum may place its discriminant itself, for alignment, by writing
// '_ tag' for it.
static unsigned genlTagFieldIndex(FnDclNode *fndcl) {
    INode *selftype = itypeGetTypeDcl(((IExpNode*)nodesGet(((FnSigNode*)fndcl->vtype)->parms, 0))->vtype);
    if (selftype->tag == StructTag) {
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&((StructNode*)selftype)->fields, cnt, nodesp)) {
            if ((*nodesp)->flags & IsTagField)
                return ((FieldDclNode*)*nodesp)->index;
        }
    }
    errorUnreachable((INode*)fndcl, "an enum comparison whose type carries no discriminant");
    return 0;
}

// A variant's tag value as a constant of its discriminant's LLVM type. A negative
// value is held sign-extended to 64 bits, and LLVMConstInt takes only a value that
// fits the type, so the bits above its width are dropped first, as a literal's are.
// structSetTagWidth has made sure the value fits that width.
LLVMValueRef genlTagConst(LLVMTypeRef tagtype, StructNode *variant) {
    unsigned int width = LLVMGetIntTypeWidth(tagtype);
    uint64_t val = (uint64_t)variant->tagnbr;
    if (width < 64)
        val &= (1ull << width) - 1;
    return LLVMConstInt(tagtype, val, 0);
}

// May the tag be used directly as an index into the vtable list?
//
// It may when every variant's tag value is its position in 'derived', which is
// the order 'structMakeVtable' prewired the list in. Auto-numbering gives exactly
// that; a pinned tag value is what takes it away.
static int genlTagsIndexVtables(StructNode *trait) {
    if (trait->derived == NULL)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    uint32_t pos = 0;
    for (nodesFor(trait->derived, cnt, nodesp)) {
        if (((StructNode*)*nodesp)->tagnbr != pos++)
            return 0;
    }
    return 1;
}

// Select the vtable a sparse tag names, by comparison rather than by index.
//
// Built as a chain of selects, innermost first, so the last variant is the
// fall-through: the tag came out of a value of this enum, so it is one of these,
// and no default arm is reachable. No basic blocks, so nothing here depends on
// where the coercion sits.
static LLVMValueRef genlVtableForTag(GenState *gen, Vtable *vtable, StructNode *trait,
                                     LLVMValueRef tagval, FieldDclNode *tagnode, int partial) {
    LLVMTypeRef tagtype = genlType(gen, tagnode->vtype);
    LLVMValueRef chosen = NULL;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(trait->derived, cnt, nodesp)) {
        StructNode *variant = (StructNode*)*nodesp;
        LLVMValueRef variantvtable = NULL;
        INode **implp;
        uint32_t implcnt;
        for (nodesFor(vtable->impl, implcnt, implp)) {
            if (((VtableImpl*)*implp)->structdcl == (INode*)variant) {
                variantvtable = ((VtableImpl*)*implp)->llvmvtablep;
                break;
            }
        }
        // structMakeVtable prewires every variant into the enum's own vtable,
        // and structVirtRefMatches maps every one into another trait's before
        // it lets a reference to the enum convert, so a miss is a broken
        // invariant rather than a program the compiler should diagnose. A trait
        // pattern's conversion is the exception: only the variants that comply
        // have one, and the others cannot reach the arm that makes it
        if (variantvtable == NULL && partial)
            continue;
        if (variantvtable == NULL)
            errorExit(ExitGen, "No vtable implementation registered for an enum variant");
        if (chosen == NULL) {
            chosen = variantvtable;   // the fall-through, filled in first
            continue;
        }
        LLVMValueRef iseq = LLVMBuildICmp(gen->builder, LLVMIntEQ, tagval,
            genlTagConst(tagtype, variant), "istag");
        chosen = LLVMBuildSelect(gen->builder, iseq, variantvtable, chosen, "vtablefortag");
    }
    return chosen;
}

// Call one of LLVM's intrinsic functions overloaded on one integer type, by
// its name: 'llvm.ctpop' on an i16 is llvm.ctpop.i16
static LLVMValueRef genlCallLlvmIntrinsic(GenState *gen, char *name, LLVMTypeRef type, LLVMValueRef *args, unsigned nargs) {
    unsigned id = LLVMLookupIntrinsicID(name, strlen(name));
    LLVMValueRef fn = LLVMGetIntrinsicDeclaration(gen->module, id, &type, 1);
    return LLVMBuildCall2(gen->builder, LLVMIntrinsicGetType(gen->context, id, &type, 1), fn, args, nargs, "");
}

// Call a C library math function on floats by its C name: the double form
// ('hypot') or, for an f32, the float form ('hypotf'). A GPU target has none
// (genlNumberIntrinsic gives those a formula first)
static LLVMValueRef genlCallLibm(GenState *gen, const char *cname, LLVMTypeRef type, LLVMValueRef *args, unsigned nargs) {
    char name[32];
    snprintf(name, sizeof(name), "%s%s", cname, LLVMGetTypeKind(type) == LLVMFloatTypeKind ? "f" : "");
    LLVMTypeRef params[2] = { type, type };
    LLVMTypeRef fntype = LLVMFunctionType(type, params, nargs, 0);
    LLVMValueRef fn = LLVMGetNamedFunction(gen->module, name);
    if (!fn)
        fn = LLVMAddFunction(gen->module, name, fntype);
    return LLVMBuildCall2(gen->builder, fntype, fn, args, nargs, "");
}

// Cone's own math (conestd's math*.cone): the C name of the function that
// computes one of the CPU's math methods in the same bits on every platform,
// or NULL where the method is still LLVM's intrinsic. The name is Cone's own, so
// LLVM neither folds the call with the host's libm nor rewrites it ('sin' and
// 'cos' to 'sincos', 'pow(x, 0.5)' to 'sqrt'). A GPU has its own instructions,
// and a WebAssembly program does not link conestd, so both keep the intrinsic.
const char *genlConeMathName(GenState *gen, int16_t kind) {
    if (gen->opt->gpu || gen->opt->wasm)
        return NULL;
    switch (kind) {
    case SinIntrinsic: return "sin";
    case CosIntrinsic: return "cos";
    case TanIntrinsic: return "tan";
    case Atan2Intrinsic: return "atan2";
    case ExpIntrinsic: return "exp";
    case LnIntrinsic: return "log";
    case PowIntrinsic: return "pow";
    case AsinIntrinsic: return "asin";
    case AcosIntrinsic: return "acos";
    case AtanIntrinsic: return "atan";
    case Exp2Intrinsic: return "exp2";
    case Log2Intrinsic: return "log2";
    case Log10Intrinsic: return "log10";
    case SinhIntrinsic: return "sinh";
    case CoshIntrinsic: return "cosh";
    case TanhIntrinsic: return "tanh";
    case HypotIntrinsic: return "hypot";
    case CbrtIntrinsic: return "cbrt";
    case PowiIntrinsic: return "powi";
    default: return NULL;
    }
}

// Call conestd's 'cone_<base>' (an f32's 'cone_<base>f') on a float, or on each
// lane of a vector of them. The declaration says the function reads and writes
// no memory, cannot unwind and returns, so a call is hoisted and shared as the
// intrinsic's was
LLVMValueRef genlCallConeMath(GenState *gen, const char *base, LLVMTypeRef type, LLVMValueRef *args, unsigned nargs) {
    if (LLVMGetTypeKind(type) == LLVMVectorTypeKind) {
        LLVMTypeRef lanetype = LLVMGetElementType(type);
        LLVMTypeRef i32 = LLVMInt32TypeInContext(gen->context);
        LLVMValueRef result = LLVMGetUndef(type);
        for (unsigned lane = 0; lane < LLVMGetVectorSize(type); ++lane) {
            LLVMValueRef idx = LLVMConstInt(i32, lane, 0);
            LLVMValueRef laneargs[2];
            // powi's exponent is one integer for every lane
            for (unsigned a = 0; a < nargs; ++a)
                laneargs[a] = (a == 1 && strcmp(base, "powi") == 0) ? args[1]
                    : LLVMBuildExtractElement(gen->builder, args[a], idx, "");
            result = LLVMBuildInsertElement(gen->builder, result,
                genlCallConeMath(gen, base, lanetype, laneargs, nargs), idx, "");
        }
        return result;
    }
    char name[32];
    snprintf(name, sizeof(name), "cone_%s%s", base, LLVMGetTypeKind(type) == LLVMFloatTypeKind ? "f" : "");
    LLVMTypeRef params[2] = { type, strcmp(base, "powi") == 0 ? LLVMInt32TypeInContext(gen->context) : type };
    LLVMTypeRef fntype = LLVMFunctionType(type, params, nargs, 0);
    LLVMValueRef fn = LLVMGetNamedFunction(gen->module, name);
    if (!fn) {
        fn = LLVMAddFunction(gen->module, name, fntype);
        LLVMAddAttributeAtIndex(fn, LLVMAttributeFunctionIndex,
            LLVMCreateEnumAttribute(gen->context, LLVMGetEnumAttributeKindForName("memory", 6), 0));
        LLVMAddAttributeAtIndex(fn, LLVMAttributeFunctionIndex,
            LLVMCreateEnumAttribute(gen->context, LLVMGetEnumAttributeKindForName("nounwind", 8), 0));
        LLVMAddAttributeAtIndex(fn, LLVMAttributeFunctionIndex,
            LLVMCreateEnumAttribute(gen->context, LLVMGetEnumAttributeKindForName("willreturn", 10), 0));
    }
    return LLVMBuildCall2(gen->builder, fntype, fn, args, nargs, "");
}

// An integer value of one width as another, its low bits kept or zeros added
static LLVMValueRef genlIntResize(GenState *gen, LLVMValueRef val, LLVMTypeRef to) {
    unsigned from = LLVMGetIntTypeWidth(LLVMTypeOf(val));
    unsigned width = LLVMGetIntTypeWidth(to);
    if (from < width)
        return LLVMBuildZExt(gen->builder, val, to, "");
    if (from > width)
        return LLVMBuildTrunc(gen->builder, val, to, "");
    return val;
}

// '<=>' on two numbers: the i32 -1, 0 or 1 that is 'greater' minus 'less', each
// a bool taken as 0 or 1. A float's are compared as IEEE total-order keys.
static LLVMValueRef genlThreeWay(GenState *gen, LLVMValueRef greater, LLVMValueRef less) {
    LLVMTypeRef i32 = LLVMInt32TypeInContext(gen->context);
    return LLVMBuildSub(gen->builder, LLVMBuildZExt(gen->builder, greater, i32, ""),
        LLVMBuildZExt(gen->builder, less, i32, ""), "");
}

// '<<' and '>>' on an integer, defined for every amount [Jon 3 Oct 2026]: the
// bits shifted past either end are gone, so an amount of the width or more
// leaves 0, or for '>>' on a signed integer the sign in every bit. The amount
// is of the integer's own type and is compared unsigned, so a negative amount
// of a signed type is past the width too. LLVM's shift by the width or more is
// poison, so the amount is compared first and the shift's result used only
// below the width; a constant amount needs no compare, and the optimizer drops
// the one it can prove, as for 'n & 63'. A constant shift is folded and
// refused past the width before this (litFoldConst, ErrorConstShift).
static LLVMValueRef genlShift(GenState *gen, int16_t op, LLVMValueRef x, LLVMValueRef n) {
    LLVMTypeRef type = LLVMTypeOf(x);
    unsigned width = LLVMGetIntTypeWidth(type);
    if (LLVMIsAConstantInt(n)) {
        if (LLVMConstIntGetZExtValue(n) < width) {
            if (op == ShlIntrinsic)
                return LLVMBuildShl(gen->builder, x, n, "");
            return op == SShrIntrinsic ? LLVMBuildAShr(gen->builder, x, n, "") : LLVMBuildLShr(gen->builder, x, n, "");
        }
        return op == SShrIntrinsic ? LLVMBuildAShr(gen->builder, x, LLVMConstInt(type, width - 1, 0), "")
            : LLVMConstNull(type);
    }
    LLVMValueRef inrange = LLVMBuildICmp(gen->builder, LLVMIntULT, n, LLVMConstInt(type, width, 0), "shiftinrange");
    // A signed right shift past the width is one by width - 1: the sign in every bit
    if (op == SShrIntrinsic) {
        LLVMValueRef amount = LLVMBuildSelect(gen->builder, inrange, n, LLVMConstInt(type, width - 1, 0), "");
        return LLVMBuildAShr(gen->builder, x, amount, "");
    }
    LLVMValueRef shifted = op == ShlIntrinsic ? LLVMBuildShl(gen->builder, x, n, "") : LLVMBuildLShr(gen->builder, x, n, "");
    return LLVMBuildSelect(gen->builder, inrange, shifted, LLVMConstNull(type), "");
}

// Expand a call to one of an integer's bit intrinsics, mem.countOnes and the
// rest, or the integer method that is its instance. A count of 0's bits is the
// width, so ctlz and cttz are told 0 is not poison; an amount is a u32, taken
// modulo the width: fshl and fshr do that themselves, and for a masked shift
// the width is a power of two, so keeping the amount's low bits does.
static LLVMValueRef genlBitIntrinsic(GenState *gen, int16_t kind, INode *type, LLVMValueRef *fnargs) {
    LLVMTypeRef inttype = genlType(gen, type);
    unsigned width = LLVMGetIntTypeWidth(inttype);
    LLVMTypeRef u32 = LLVMInt32TypeInContext(gen->context);
    LLVMValueRef args[3];
    args[0] = fnargs[0];
    switch (kind) {
    case CountOnesIntrinsic:
        return genlIntResize(gen, genlCallLlvmIntrinsic(gen, "llvm.ctpop", inttype, args, 1), u32);
    case LeadingZerosIntrinsic:
    case TrailingZerosIntrinsic:
        args[1] = LLVMConstInt(LLVMInt1TypeInContext(gen->context), 0, 0);
        return genlIntResize(gen, genlCallLlvmIntrinsic(gen,
            kind == LeadingZerosIntrinsic ? "llvm.ctlz" : "llvm.cttz", inttype, args, 2), u32);
    case RotateLeftIntrinsic:
    case RotateRightIntrinsic:
        args[1] = fnargs[0];
        args[2] = genlIntResize(gen, fnargs[1], inttype);
        return genlCallLlvmIntrinsic(gen, kind == RotateLeftIntrinsic ? "llvm.fshl" : "llvm.fshr", inttype, args, 3);
    case ShlMaskedIntrinsic:
    case ShrMaskedIntrinsic: {
        LLVMValueRef amount = LLVMBuildAnd(gen->builder, genlIntResize(gen, fnargs[1], inttype),
            LLVMConstInt(inttype, width - 1, 0), "");
        if (kind == ShlMaskedIntrinsic)
            return LLVMBuildShl(gen->builder, fnargs[0], amount, "");
        return itypeGetTypeDcl(type)->tag == IntNbrTag ? LLVMBuildAShr(gen->builder, fnargs[0], amount, "")
            : LLVMBuildLShr(gen->builder, fnargs[0], amount, "");
    }
    default:
        errorExit(ExitGen, "Internal error: no generation for bit intrinsic %d", (int)kind);
        return NULL;
    }
}

// A float's encoding (corenumber.c, nbrFloatBitMethods): the value's bits as an
// integer of its width, or an integer's as the float, are a bitcast, and the
// rest one shift or mask of those bits. 'exponent' is the stored field less the
// bias and 'mantissa' the stored fraction, as they lie, with no adjustment for
// zero, a subnormal, an infinity or a NaN; 'signBit' is the sign bit alone, so
// true for -0.0 and for a NaN that has it set
static LLVMValueRef genlFloatBits(GenState *gen, int16_t kind, LLVMValueRef arg, LLVMTypeRef rettype) {
    if (kind == FloatFromBitsIntrinsic)
        return LLVMBuildBitCast(gen->builder, arg, rettype, "frombits");
    int is32 = LLVMGetTypeKind(LLVMTypeOf(arg)) == LLVMFloatTypeKind;
    unsigned mantbits = is32 ? 23 : 52;
    LLVMTypeRef inttype = LLVMIntTypeInContext(gen->context, is32 ? 32 : 64);
    LLVMValueRef bits = LLVMBuildBitCast(gen->builder, arg, inttype, "bits");
    switch (kind) {
    case FloatBitsIntrinsic:
        return bits;
    case FloatSignBitIntrinsic:
        return LLVMBuildICmp(gen->builder, LLVMIntSLT, bits, LLVMConstNull(inttype), "signbit");
    case FloatMantissaIntrinsic:
        return LLVMBuildAnd(gen->builder, bits, LLVMConstInt(inttype, (1ULL << mantbits) - 1, 0), "mantissa");
    case FloatExponentIntrinsic: {
        LLVMTypeRef i32 = LLVMInt32TypeInContext(gen->context);
        LLVMValueRef field = LLVMBuildAnd(gen->builder,
            LLVMBuildLShr(gen->builder, bits, LLVMConstInt(inttype, mantbits, 0), ""),
            LLVMConstInt(inttype, is32 ? 0xFF : 0x7FF, 0), "");
        if (!is32)
            field = LLVMBuildTrunc(gen->builder, field, i32, "");
        return LLVMBuildSub(gen->builder, field, LLVMConstInt(i32, is32 ? 127 : 1023, 0), "exponent");
    }
    default:
        errorExit(ExitGen, "Internal error: no generation for float encoding intrinsic %d", (int)kind);
        return NULL;
    }
}

// isNaN, isInfinite and isFinite on a GPU, asked of the bits. A Vulkan driver
// may assume a float operation sees no NaN and no infinity (the module declares
// no SignedZeroInfNanPreserve), and then answers a float comparison for one
// wrongly; integer tests it cannot assume away. With the sign bit cleared, an
// infinity is the exponent all ones and nothing else, a NaN is above it, and a
// finite value below it
static LLVMValueRef genlGpuFloatClass(GenState *gen, int16_t kind, LLVMTypeRef llvmtype, LLVMValueRef x) {
    int is32 = LLVMGetTypeKind(llvmtype) == LLVMFloatTypeKind;
    LLVMTypeRef inttype = LLVMIntTypeInContext(gen->context, is32 ? 32 : 64);
    LLVMValueRef infinity = LLVMConstInt(inttype, is32 ? 0x7F800000ULL : 0x7FF0000000000000ULL, 0);
    LLVMValueRef mag = LLVMBuildAnd(gen->builder, LLVMBuildBitCast(gen->builder, x, inttype, ""),
        LLVMConstInt(inttype, is32 ? 0x7FFFFFFFULL : 0x7FFFFFFFFFFFFFFFULL, 0), "");
    LLVMIntPredicate test = kind == IsNanIntrinsic ? LLVMIntUGT
        : kind == IsInfiniteIntrinsic ? LLVMIntEQ : LLVMIntULT;
    return LLVMBuildICmp(gen->builder, test, mag, infinity, "");
}

// Expand a call to one of a number's methods, abs, min, max, floor, ceil, round
// and fma, whose type is a number or a vector of them (the vector's methods
// carry the vector as their typearg), so one lowering serves both: LLVM's
// intrinsics are overloaded on the whole vector as they are on a number. Which
// of the number's kinds it is comes from the lane type of the Cone type. A
// float's minimum and maximum answer a NaN where either is a NaN, and -0.0
// below 0.0 (LLVM's minimum and maximum, as the vector reductions are); clamp
// is the maximum with lo then the minimum with hi, so a NaN in any gives a
// NaN, and where lo > hi it gives hi. An integer's abs wraps its smallest
// value to itself, as negation does (the flag says that value is not poison).
static LLVMValueRef genlNumberIntrinsic(GenState *gen, int16_t kind, INode *type, LLVMValueRef *fnargs) {
    INode *dcl = itypeGetTypeDcl(type);
    INode *lane = dcl->tag == VectorTag ? itypeGetTypeDcl(vectorElemType(dcl)) : dcl;
    int isfloat = lane->tag == FloatNbrTag;
    int issigned = lane->tag == IntNbrTag;
    LLVMTypeRef llvmtype = genlType(gen, type);
    LLVMValueRef args[3];
    args[0] = fnargs[0];
    const char *conemath = genlConeMathName(gen, kind);
    if (conemath) {
        unsigned nargs = (kind == Atan2Intrinsic || kind == PowIntrinsic || kind == HypotIntrinsic || kind == PowiIntrinsic) ? 2 : 1;
        if (nargs == 2)
            args[1] = fnargs[1];
        return genlCallConeMath(gen, conemath, llvmtype, args, nargs);
    }
    switch (kind) {
    case AbsIntrinsic:
        if (isfloat)
            return genlCallLlvmIntrinsic(gen, "llvm.fabs", llvmtype, args, 1);
        args[1] = LLVMConstInt(LLVMInt1TypeInContext(gen->context), 0, 0);
        return genlCallLlvmIntrinsic(gen, "llvm.abs", llvmtype, args, 2);
    case MinIntrinsic:
        args[1] = fnargs[1];
        return genlCallLlvmIntrinsic(gen, isfloat ? "llvm.minimum" : issigned ? "llvm.smin" : "llvm.umin", llvmtype, args, 2);
    case MaxIntrinsic:
        args[1] = fnargs[1];
        return genlCallLlvmIntrinsic(gen, isfloat ? "llvm.maximum" : issigned ? "llvm.smax" : "llvm.umax", llvmtype, args, 2);
    case ClampIntrinsic: {
        args[1] = fnargs[1];
        LLVMValueRef raised = genlCallLlvmIntrinsic(gen, isfloat ? "llvm.maximum" : issigned ? "llvm.smax" : "llvm.umax", llvmtype, args, 2);
        args[0] = raised;
        args[1] = fnargs[2];
        return genlCallLlvmIntrinsic(gen, isfloat ? "llvm.minimum" : issigned ? "llvm.smin" : "llvm.umin", llvmtype, args, 2);
    }
    case FloorIntrinsic:
        return genlCallLlvmIntrinsic(gen, "llvm.floor", llvmtype, args, 1);
    case CeilIntrinsic:
        return genlCallLlvmIntrinsic(gen, "llvm.ceil", llvmtype, args, 1);
    case RoundIntrinsic:
        return genlCallLlvmIntrinsic(gen, "llvm.round", llvmtype, args, 1);
    case FmaIntrinsic:
        args[1] = fnargs[1];
        args[2] = fnargs[2];
        return genlCallLlvmIntrinsic(gen, "llvm.fma", llvmtype, args, 3);

    // A float's, each LLVM's intrinsic of the same meaning (the libm call it
    // folds to or becomes on a CPU, the GLSL.std.450 instruction on a GPU)
    case TruncIntrinsic: return genlCallLlvmIntrinsic(gen, "llvm.trunc", llvmtype, args, 1);
    case CopysignIntrinsic:
        args[1] = fnargs[1];
        if (gen->opt->gpu) {
            // The SPIR-V backend cannot select copysign: x's bits below the
            // sign, joined to the sign bit of 'sign', exact as the intrinsic is
            unsigned bits = LLVMGetTypeKind(llvmtype) == LLVMFloatTypeKind ? 32 : 64;
            LLVMTypeRef inttype = LLVMIntTypeInContext(gen->context, bits);
            LLVMValueRef signbit = LLVMConstInt(inttype, 1ULL << (bits - 1), 0);
            LLVMValueRef mag = LLVMBuildAnd(gen->builder, LLVMBuildBitCast(gen->builder, args[0], inttype, ""),
                LLVMConstInt(inttype, (1ULL << (bits - 1)) - 1, 0), "");
            LLVMValueRef sgn = LLVMBuildAnd(gen->builder, LLVMBuildBitCast(gen->builder, args[1], inttype, ""), signbit, "");
            return LLVMBuildBitCast(gen->builder, LLVMBuildOr(gen->builder, mag, sgn, ""), llvmtype, "");
        }
        return genlCallLlvmIntrinsic(gen, "llvm.copysign", llvmtype, args, 2);
    case TanIntrinsic: return genlCallLlvmIntrinsic(gen, "llvm.tan", llvmtype, args, 1);
    case AsinIntrinsic: return genlCallLlvmIntrinsic(gen, "llvm.asin", llvmtype, args, 1);
    case AcosIntrinsic: return genlCallLlvmIntrinsic(gen, "llvm.acos", llvmtype, args, 1);
    case AtanIntrinsic: return genlCallLlvmIntrinsic(gen, "llvm.atan", llvmtype, args, 1);
    case Atan2Intrinsic:
        args[1] = fnargs[1];
        return genlCallLlvmIntrinsic(gen, "llvm.atan2", llvmtype, args, 2);
    case ExpIntrinsic: return genlCallLlvmIntrinsic(gen, "llvm.exp", llvmtype, args, 1);
    case Exp2Intrinsic: return genlCallLlvmIntrinsic(gen, "llvm.exp2", llvmtype, args, 1);
    case LnIntrinsic: return genlCallLlvmIntrinsic(gen, "llvm.log", llvmtype, args, 1);
    case Log2Intrinsic: return genlCallLlvmIntrinsic(gen, "llvm.log2", llvmtype, args, 1);
    case Log10Intrinsic: return genlCallLlvmIntrinsic(gen, "llvm.log10", llvmtype, args, 1);
    case SinhIntrinsic: return genlCallLlvmIntrinsic(gen, "llvm.sinh", llvmtype, args, 1);
    case CoshIntrinsic: return genlCallLlvmIntrinsic(gen, "llvm.cosh", llvmtype, args, 1);
    case TanhIntrinsic: return genlCallLlvmIntrinsic(gen, "llvm.tanh", llvmtype, args, 1);
    case PowIntrinsic:
        args[1] = fnargs[1];
        return genlCallLlvmIntrinsic(gen, "llvm.pow", llvmtype, args, 2);
    case PowiIntrinsic: {
        // llvm.powi is overloaded on the float and on the integer exponent
        LLVMTypeRef types[2] = { llvmtype, LLVMTypeOf(fnargs[1]) };
        args[1] = fnargs[1];
        if (gen->opt->gpu) {
            // The SPIR-V backend has no powi, and GLSL's pow is undefined for a
            // negative base and for 0 to a power of 0 or less. So: pow of |x| to
            // the exponent as a float, negated where x < 0 and the exponent is
            // odd, and 1 for an exponent of 0. (A zero base to a negative power
            // is whatever GLSL's pow gives; the sign of -0.0 is lost.)
            LLVMTypeRef inttype = LLVMTypeOf(fnargs[1]);
            LLVMValueRef mag = genlCallLlvmIntrinsic(gen, "llvm.fabs", llvmtype, args, 1);
            LLVMValueRef powargs[2] = { mag, LLVMBuildSIToFP(gen->builder, fnargs[1], llvmtype, "powiexp") };
            LLVMValueRef p = genlCallLlvmIntrinsic(gen, "llvm.pow", llvmtype, powargs, 2);
            LLVMValueRef odd = LLVMBuildICmp(gen->builder, LLVMIntNE,
                LLVMBuildAnd(gen->builder, fnargs[1], LLVMConstInt(inttype, 1, 0), ""), LLVMConstInt(inttype, 0, 0), "");
            LLVMValueRef neg = LLVMBuildAnd(gen->builder, odd,
                LLVMBuildFCmp(gen->builder, LLVMRealOLT, args[0], LLVMConstNull(llvmtype), ""), "");
            LLVMValueRef signed_p = LLVMBuildSelect(gen->builder, neg, LLVMBuildFNeg(gen->builder, p, ""), p, "");
            LLVMValueRef zeroexp = LLVMBuildICmp(gen->builder, LLVMIntEQ, fnargs[1], LLVMConstInt(inttype, 0, 0), "");
            return LLVMBuildSelect(gen->builder, zeroexp, LLVMConstReal(llvmtype, 1.0), signed_p, "");
        }
        unsigned id = LLVMLookupIntrinsicID("llvm.powi", 9);
        LLVMValueRef fn = LLVMGetIntrinsicDeclaration(gen->module, id, types, 2);
        return LLVMBuildCall2(gen->builder, LLVMIntrinsicGetType(gen->context, id, types, 2), fn, args, 2, "");
    }
    case HypotIntrinsic:
        args[1] = fnargs[1];
        if (gen->opt->gpu) {
            // No C library there: sqrt(x*x + y*y), with no protection from
            // overflow or underflow of the squares, and NaN for (inf, NaN)
            LLVMValueRef fmaargs[3] = { args[0], args[0], LLVMBuildFMul(gen->builder, args[1], args[1], "") };
            LLVMValueRef sumsq = genlCallLlvmIntrinsic(gen, "llvm.fma", llvmtype, fmaargs, 3);
            return genlCallLlvmIntrinsic(gen, "llvm.sqrt", llvmtype, &sumsq, 1);
        }
        // An f32 goes through the double form: the UCRT has no 'hypotf' symbol
        // (it is inline there, over '_hypotf'), as it has no 'fabsf'
        if (LLVMGetTypeKind(llvmtype) == LLVMFloatTypeKind) {
            LLVMTypeRef dbl = LLVMDoubleTypeInContext(gen->context);
            LLVMValueRef wide[2] = { LLVMBuildFPExt(gen->builder, args[0], dbl, ""), LLVMBuildFPExt(gen->builder, args[1], dbl, "") };
            return LLVMBuildFPTrunc(gen->builder, genlCallLibm(gen, "hypot", dbl, wide, 2), llvmtype, "");
        }
        return genlCallLibm(gen, "hypot", llvmtype, args, 2);
    case CbrtIntrinsic:
        if (gen->opt->gpu) {
            // No C library there: the sign of x times 2^(log2|x| / 3). Within a
            // few ulp, and a negative zero gives a positive zero
            LLVMValueRef mag = genlCallLlvmIntrinsic(gen, "llvm.fabs", llvmtype, args, 1);
            LLVMValueRef lg = genlCallLlvmIntrinsic(gen, "llvm.log2", llvmtype, &mag, 1);
            LLVMValueRef third = LLVMBuildFDiv(gen->builder, lg, LLVMConstReal(llvmtype, 3.0), "");
            LLVMValueRef root = genlCallLlvmIntrinsic(gen, "llvm.exp2", llvmtype, &third, 1);
            LLVMValueRef neg = LLVMBuildFCmp(gen->builder, LLVMRealOLT, args[0], LLVMConstNull(llvmtype), "");
            return LLVMBuildSelect(gen->builder, neg, LLVMBuildFNeg(gen->builder, root, ""), root, "");
        }
        return genlCallLibm(gen, "cbrt", llvmtype, args, 1);
    case IsNanIntrinsic:
        if (gen->opt->gpu)
            return genlGpuFloatClass(gen, kind, llvmtype, args[0]);
        return LLVMBuildFCmp(gen->builder, LLVMRealUNE, args[0], args[0], "");
    case IsInfiniteIntrinsic: {
        if (gen->opt->gpu)
            return genlGpuFloatClass(gen, kind, llvmtype, args[0]);
        LLVMValueRef mag = genlCallLlvmIntrinsic(gen, "llvm.fabs", llvmtype, args, 1);
        return LLVMBuildFCmp(gen->builder, LLVMRealOEQ, mag, LLVMConstReal(llvmtype, HUGE_VAL), "");
    }
    case IsFiniteIntrinsic: {
        if (gen->opt->gpu)
            return genlGpuFloatClass(gen, kind, llvmtype, args[0]);
        LLVMValueRef mag = genlCallLlvmIntrinsic(gen, "llvm.fabs", llvmtype, args, 1);
        return LLVMBuildFCmp(gen->builder, LLVMRealOLT, mag, LLVMConstReal(llvmtype, HUGE_VAL), "");
    }
    default:
        errorExit(ExitGen, "Internal error: no generation for number intrinsic %d", (int)kind);
        return NULL;
    }
}

// Expand a call to an intrinsic declared in core with '@intrinsic'. What each
// one means is the registry's (ir/stmt/intrinsic.c) and the reference manual's
// (safe-intrinsics.html); this is LLVM's implementation of it. The type it acts on
// is the Cone type the instance carries, 'typearg', never an argument's LLVM
// type. Answers NULL for one that gives no value.
// ---- mem.cpuHas -------------------------------------------------------------
// The processor's features, asked of 'cpuid' once and kept in an internal
// global of the module: a function that answers a mask, a bit for each name
// '@target' knows. Bit 63 is set once answered, so 0 means "not yet asked".
static const char *cpuFeatureNames[] = {"sse4.1", "ssse3", "sse4.2", "aes", "pclmul", "sha", "fma", "avx2", "vpclmulqdq", "avx512f"};

static LLVMValueRef genlCpuid(GenState *gen, LLVMBuilderRef b, unsigned leaf, unsigned reg) {
    LLVMTypeRef i32 = LLVMInt32TypeInContext(gen->context);
    // One register back as a plain i32 (a struct of four would be rewritten
    // by the C ABI pass, which takes the asm for a function): the leaf's
    // sub-leaf is 0, and the register wanted is moved into eax
    static const char *templates[3] = {
        "xorl %ecx, %ecx\n\tcpuid",
        "xorl %ecx, %ecx\n\tcpuid\n\tmovl %ebx, %eax",
        "xorl %ecx, %ecx\n\tcpuid\n\tmovl %ecx, %eax"};
    LLVMTypeRef asmtype = LLVMFunctionType(i32, &i32, 1, 0);
    static const char constraints[] = "={ax},0,~{bx},~{cx},~{dx},~{dirflag},~{fpsr},~{flags}";
    LLVMValueRef asmfn = LLVMGetInlineAsm(asmtype, (char *)templates[reg], strlen(templates[reg]),
        constraints, sizeof(constraints) - 1, 1, 0, LLVMInlineAsmDialectATT, 0);
    LLVMValueRef arg = LLVMConstInt(i32, leaf, 0);
    return LLVMBuildCall2(b, asmtype, asmfn, &arg, 1, "cpuid");
}

// XCR0's low half: the register state the OS saves. 'xgetbv' faults unless
// leaf 1's OSXSAVE bit is set, so it is asked only where that is.
static LLVMValueRef genlXgetbv(GenState *gen, LLVMBuilderRef b) {
    LLVMTypeRef i32 = LLVMInt32TypeInContext(gen->context);
    LLVMTypeRef asmtype = LLVMFunctionType(i32, &i32, 1, 0);
    static const char templat[] = "xgetbv";
    static const char constraints[] = "={ax},{cx},~{dx},~{dirflag},~{fpsr},~{flags}";
    LLVMValueRef asmfn = LLVMGetInlineAsm(asmtype, (char *)templat, strlen(templat),
        constraints, sizeof(constraints) - 1, 1, 0, LLVMInlineAsmDialectATT, 0);
    LLVMValueRef arg = LLVMConstInt(i32, 0, 0);
    return LLVMBuildCall2(b, asmtype, asmfn, &arg, 1, "xcr0");
}

static void genlFnAttribute(GenState *gen, LLVMValueRef fn, const char *name) {
    LLVMAddAttributeAtIndex(fn, LLVMAttributeFunctionIndex,
        LLVMCreateEnumAttribute(gen->context, LLVMGetEnumAttributeKindForName(name, strlen(name)), 0));
}

// Asks 'cpuid', keeps the mask in 'cache' and answers it
static LLVMValueRef genlCpuFeaturesAsk(GenState *gen, LLVMValueRef cache) {
    LLVMTypeRef i32 = LLVMInt32TypeInContext(gen->context);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(gen->context);
    LLVMValueRef fn = LLVMAddFunction(gen->module, "cone.cpufeatures.ask", LLVMFunctionType(i64, NULL, 0, 0));
    LLVMSetLinkage(fn, LLVMInternalLinkage);
    genlFnAttribute(gen, fn, "noinline");
    genlFnAttribute(gen, fn, "cold");
    LLVMBuilderRef b = LLVMCreateBuilderInContext(gen->context);
    LLVMBasicBlockRef ask = LLVMAppendBasicBlockInContext(gen->context, fn, "ask");
    LLVMPositionBuilderAtEnd(b, ask);
    LLVMValueRef maxleaf = genlCpuid(gen, b, 0, 0);     // leaf 0's eax
    LLVMValueRef ecx1 = genlCpuid(gen, b, 1, 2);        // leaf 1's ecx
    LLVMValueRef ebx7 = genlCpuid(gen, b, 7, 1);        // leaf 7's ebx
    LLVMValueRef ecx7 = genlCpuid(gen, b, 7, 2);        // leaf 7's ecx
    // Leaf 7 only answers where the processor has it
    LLVMValueRef has7 = LLVMBuildICmp(b, LLVMIntUGE, maxleaf, LLVMConstInt(i32, 7, 0), "has7");
    ebx7 = LLVMBuildSelect(b, has7, ebx7, LLVMConstInt(i32, 0, 0), "ebx7ok");
    ecx7 = LLVMBuildSelect(b, has7, ecx7, LLVMConstInt(i32, 0, 0), "ecx7ok");
    // Each name's bit: leaf 1 ecx has pclmul 1, ssse3 9, sse4.1 19, sse4.2 20, aes 25; leaf 7 ebx has sha 29
    // 'fma', 'avx2', 'vpclmulqdq' and 'avx512f' use the wider registers: besides their own bits (leaf 1 ecx 12;
    // leaf 7 ebx 5, ecx 10 and ebx 16) they need OSXSAVE (ecx 27), AVX (ecx 28) and an OS that saves those
    // registers: XMM and YMM (XCR0 bits 1 and 2), and for 'avx512f' the mask and ZMM ones too (bits 5 to 7)
    LLVMValueRef need = LLVMConstInt(i32, (1u << 27) | (1u << 28), 0);
    LLVMValueRef hasbits = LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildAnd(b, ecx1, need, "vexbits"), need, "hasbits");
    LLVMBasicBlockRef askos = LLVMAppendBasicBlockInContext(gen->context, fn, "askos");
    LLVMBasicBlockRef answer = LLVMAppendBasicBlockInContext(gen->context, fn, "answer");
    LLVMBuildCondBr(b, hasbits, askos, answer);
    LLVMPositionBuilderAtEnd(b, askos);
    LLVMValueRef saved = genlXgetbv(gen, b);
    LLVMBuildBr(b, answer);
    LLVMPositionBuilderAtEnd(b, answer);
    LLVMValueRef xcr0 = LLVMBuildPhi(b, i32, "xcr0saved");
    LLVMValueRef incoming[2] = { saved, LLVMConstInt(i32, 0, 0) };
    LLVMBasicBlockRef blocks[2] = { askos, ask };
    LLVMAddIncoming(xcr0, incoming, blocks, 2);
    LLVMValueRef ymm = LLVMConstInt(i32, 0x06, 0);
    LLVMValueRef zmm = LLVMConstInt(i32, 0xE6, 0);
    LLVMValueRef osword = LLVMBuildZExt(b,
        LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildAnd(b, xcr0, ymm, "ymmbits"), ymm, "ymm"), i32, "osymm");
    LLVMValueRef oszmm = LLVMBuildZExt(b,
        LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildAnd(b, xcr0, zmm, "zmmbits"), zmm, "zmm"), i32, "oszmm");
    // bit 0 of each word: the feature's own bit and the OS's answer together
    LLVMValueRef fmaword = LLVMBuildAnd(b, LLVMBuildLShr(b, ecx1, LLVMConstInt(i32, 12, 0), "fmash"), osword, "fma");
    LLVMValueRef avx2word = LLVMBuildAnd(b, LLVMBuildLShr(b, ebx7, LLVMConstInt(i32, 5, 0), "avx2sh"), osword, "avx2");
    LLVMValueRef vpclmulword = LLVMBuildAnd(b, LLVMBuildLShr(b, ecx7, LLVMConstInt(i32, 10, 0), "vpclmulsh"), osword, "vpclmul");
    LLVMValueRef avx512word = LLVMBuildAnd(b, LLVMBuildLShr(b, ebx7, LLVMConstInt(i32, 16, 0), "avx512sh"), oszmm, "avx512f");
    struct { LLVMValueRef src; unsigned bit; unsigned idx; } feats[] = {
        {ecx1, 19, 0}, {ecx1, 9, 1}, {ecx1, 20, 2}, {ecx1, 25, 3}, {ecx1, 1, 4}, {ebx7, 29, 5}, {fmaword, 0, 6}, {avx2word, 0, 7},
        {vpclmulword, 0, 8}, {avx512word, 0, 9}};
    LLVMValueRef mask = LLVMConstInt(i64, 1ULL << 63, 0);
    for (int i = 0; i < (int)(sizeof(feats) / sizeof(feats[0])); ++i) {
        LLVMValueRef bit = LLVMBuildAnd(b, LLVMBuildLShr(b, feats[i].src, LLVMConstInt(i32, feats[i].bit, 0), "sh"),
            LLVMConstInt(i32, 1, 0), "bit");
        bit = LLVMBuildShl(b, LLVMBuildZExt(b, bit, i64, "wide"), LLVMConstInt(i64, feats[i].idx, 0), "place");
        mask = LLVMBuildOr(b, mask, bit, "mask");
    }
    LLVMBuildStore(b, mask, cache);
    LLVMBuildRet(b, mask);
    LLVMDisposeBuilder(b);
    return fn;
}

// The mask, from the cache once it is there. Always inlined, so that 'cpuHas'
// in a function called for a few bytes costs a load and a test, not a call
static LLVMValueRef genlCpuFeatures(GenState *gen) {
    LLVMValueRef fn = LLVMGetNamedFunction(gen->module, "cone.cpufeatures");
    if (fn)
        return fn;
    LLVMTypeRef i64 = LLVMInt64TypeInContext(gen->context);
    fn = LLVMAddFunction(gen->module, "cone.cpufeatures", LLVMFunctionType(i64, NULL, 0, 0));
    LLVMSetLinkage(fn, LLVMInternalLinkage);
    genlFnAttribute(gen, fn, "alwaysinline");
    LLVMValueRef cache = LLVMAddGlobal(gen->module, i64, "cone.cpufeatures.cache");
    LLVMSetLinkage(cache, LLVMInternalLinkage);
    LLVMSetInitializer(cache, LLVMConstInt(i64, 0, 0));
    LLVMValueRef askfn = genlCpuFeaturesAsk(gen, cache);
    LLVMBuilderRef b = LLVMCreateBuilderInContext(gen->context);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(gen->context, fn, "entry");
    LLVMBasicBlockRef known = LLVMAppendBasicBlockInContext(gen->context, fn, "known");
    LLVMBasicBlockRef unknown = LLVMAppendBasicBlockInContext(gen->context, fn, "unknown");
    LLVMPositionBuilderAtEnd(b, entry);
    LLVMValueRef cached = LLVMBuildLoad2(b, i64, cache, "cached");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, cached, LLVMConstInt(i64, 0, 0), "isknown"), known, unknown);
    LLVMPositionBuilderAtEnd(b, known);
    LLVMBuildRet(b, cached);
    LLVMPositionBuilderAtEnd(b, unknown);
    LLVMBuildRet(b, LLVMBuildCall2(b, LLVMGlobalGetValueType(askfn), askfn, NULL, 0, "asked"));
    LLVMDisposeBuilder(b);
    return fn;
}

// The feature name a constant 'str' value holds ({ptr, len}, the pointer a
// string's global), or -1 for one that is no constant or no known name
static int genlCpuFeatureIndex(LLVMValueRef str) {
    if (!LLVMIsConstant(str))
        return -1;
    LLVMValueRef ptr = LLVMGetAggregateElement(str, 0);
    LLVMValueRef len = LLVMGetAggregateElement(str, 1);
    if (ptr == NULL || len == NULL || !LLVMIsConstant(len))
        return -1;
    while (ptr && LLVMIsAConstantExpr(ptr))
        ptr = LLVMGetOperand(ptr, 0);
    if (ptr == NULL || !LLVMIsAGlobalVariable(ptr) || LLVMGetInitializer(ptr) == NULL)
        return -1;
    size_t size = 0;
    const char *text = LLVMGetAsString(LLVMGetInitializer(ptr), &size);
    size_t n = (size_t)LLVMConstIntGetZExtValue(len);
    if (text == NULL || n > size)
        return -1;
    for (int i = 0; i < (int)(sizeof(cpuFeatureNames) / sizeof(cpuFeatureNames[0])); ++i)
        if (strlen(cpuFeatureNames[i]) == n && memcmp(cpuFeatureNames[i], text, n) == 0)
            return i;
    return -1;
}

static LLVMValueRef genlDeclaredIntrinsic(GenState *gen, FnDclNode *fndcl, LLVMValueRef *fnargs) {
    IntrinsicNode *intrinsic = (IntrinsicNode *)fndcl->value;
    INode *type = intrinsic->typearg;
    switch (intrinsic->intrinsicFn) {
    // Constants for the target, from the type alone
    case SizeofIntrinsic:
        return genlSizeof(gen, type);
    case AlignofIntrinsic:
        return genlAlignof(gen, type);
    case NeedsFinalIntrinsic:
        return LLVMConstInt(genlType(gen, (INode*)boolType), itypeNeedsFinal(type), 0);
    // The address of T's record, a constant this object builds once
    case TypeRecordIntrinsic:
        return genlTypeRecord(gen, type, ((FnSigNode *)fndcl->vtype)->rettype);
    case HoldsTracedIntrinsic:
        return LLVMConstInt(genlType(gen, (INode*)boolType), itypeHoldsTraced(type), 0);

    // Each traced reference in the value at the pointer, handed to its region
    case TraceIntrinsic:
        genlTraceAt(gen, fnargs[0], type, fnargs[1]);
        return NULL;

    // Every root on the chain of frames (genlRootFrame): conestd walks it
    case TraceRootsIntrinsic: {
        LLVMTypeRef u32 = LLVMInt32TypeInContext(gen->context);
        LLVMTypeRef fntype = LLVMFunctionType(LLVMVoidTypeInContext(gen->context), &u32, 1, 0);
        LLVMValueRef fn = LLVMGetNamedFunction(gen->module, "cone_traceRoots");
        if (fn == NULL)
            fn = LLVMAddFunction(gen->module, "cone_traceRoots", fntype);
        LLVMBuildCall2(gen->builder, fntype, fn, fnargs, 1, "");
        return NULL;
    }

    // The death of the value at the pointer, in place
    case FinalizeIntrinsic:
        genlFinalizeAt(gen, fnargs[0], type);
        return NULL;

    // A slice is the {pointer, length} pair; the pointer is the first element's.
    // An owner of an array body is the same pair
    case SliceFromPartsIntrinsic:
    case SliceFromPartsMutIntrinsic:
    case SliceFromPartsUniIntrinsic:
    case UniArrayFromPartsIntrinsic: {
        LLVMTypeRef slicetype = genlType(gen, ((FnSigNode *)fndcl->vtype)->rettype);
        LLVMValueRef slice = LLVMGetUndef(slicetype);
        // A null pointer is the absence of an Option of a slice, so a slice
        // never holds one: where there is no block (an unallocated List, a
        // length of nothing) the pointer is the element's alignment, as Rust's
        // NonNull::dangling(), aligned and never dereferenced. Every slice made
        // from a raw pointer comes through here.
        LLVMValueRef ptr = fnargs[0];
        unsigned align = LLVMABIAlignmentOfType(gen->datalayout, genlType(gen, type));
        LLVMValueRef dangling = LLVMConstIntToPtr(LLVMConstInt(genlUsize(gen), align ? align : 1, 0), LLVMTypeOf(ptr));
        ptr = LLVMBuildSelect(gen->builder, LLVMBuildIsNull(gen->builder, ptr, "noblock"), dangling, ptr, "sliceaddr");
        slice = LLVMBuildInsertValue(gen->builder, slice, ptr, 0, "sliceptr");
        return LLVMBuildInsertValue(gen->builder, slice, fnargs[1], 1, "slice");
    }

    // A load and a store that leave ownership to the caller: nothing at the
    // slot is finalized or released, and the value read is the caller's
    case ReadRawIntrinsic:
        return LLVMBuildLoad2(gen->builder, genlType(gen, type), fnargs[0], "rawread");
    // The value is moved in and ends there, finalized by no one: nothing to generate
    case ForgetIntrinsic:
        return NULL;
    case WriteRawIntrinsic:
        LLVMBuildStore(gen->builder, fnargs[1], fnargs[0]);
        // A type that places values here says how a collector reaches them
        // (GcTraceElements); one that marks while the program runs also hears of the store
        genlBarrierAt(gen, fnargs[0], type);
        return NULL;

    // A block move of 'count' values, the two ranges free to overlap. It tells no
    // write barrier: it is for a move that stays inside one container (a shift, a
    // swap, a sort's merge), and a collector traces a container whole, so a
    // reference moved within it is never hidden from a collector that has finished
    // with the container. A move from one container into another is 'moveRawInto'
    case MoveRawIntrinsic: {
        unsigned align = LLVMABIAlignmentOfType(gen->datalayout, genlType(gen, type));
        LLVMValueRef bytes = LLVMBuildMul(gen->builder, fnargs[2], genlSizeof(gen, type), "movebytes");
        LLVMBuildMemMove(gen->builder, fnargs[0], align, fnargs[1], align, bytes);
        return NULL;
    }

    // The same block move into a container other than the one the values came
    // from, which a collector may have finished marking: each value now at the
    // destination is handed to the write barrier (genlBarrierAt) as writeRaw's is,
    // in a loop over 'count'. A type holding no reference into a region with a
    // write barrier gets the plain block move and nothing more
    case MoveRawIntoIntrinsic: {
        unsigned align = LLVMABIAlignmentOfType(gen->datalayout, genlType(gen, type));
        LLVMValueRef bytes = LLVMBuildMul(gen->builder, fnargs[2], genlSizeof(gen, type), "movebytes");
        LLVMBuildMemMove(gen->builder, fnargs[0], align, fnargs[1], align, bytes);
        if (!itypeHoldsBarriered(type))
            return NULL;
        LLVMTypeRef usize = genlUsize(gen);
        LLVMTypeRef elemllvm = genlType(gen, type);
        LLVMBasicBlockRef entryblk = LLVMGetInsertBlock(gen->builder);
        LLVMBasicBlockRef loopblk = genlInsertBlock(gen, "moveintoloop");
        LLVMBasicBlockRef doneblk = genlInsertBlock(gen, "moveintodone");
        LLVMValueRef none = LLVMBuildICmp(gen->builder, LLVMIntEQ, fnargs[2], LLVMConstInt(usize, 0, 0), "moveintonone");
        LLVMBuildCondBr(gen->builder, none, doneblk, loopblk);
        LLVMPositionBuilderAtEnd(gen->builder, loopblk);
        LLVMValueRef counter = LLVMBuildPhi(gen->builder, usize, "moveintoindex");
        LLVMValueRef elemptr = LLVMBuildInBoundsGEP2(gen->builder, elemllvm, fnargs[0], &counter, 1, "moveintoelem");
        genlBarrierAt(gen, elemptr, type);
        LLVMValueRef next = LLVMBuildAdd(gen->builder, counter, LLVMConstInt(usize, 1, 0), "moveintonext");
        LLVMValueRef more = LLVMBuildICmp(gen->builder, LLVMIntULT, next, fnargs[2], "moveintomore");
        // The walk may have split the loop's block, so the back edge leaves from wherever the builder is now
        LLVMBasicBlockRef loopend = LLVMGetInsertBlock(gen->builder);
        LLVMBuildCondBr(gen->builder, more, loopblk, doneblk);
        LLVMValueRef incoming[2] = { LLVMConstInt(usize, 0, 0), next };
        LLVMBasicBlockRef fromblks[2] = { entryblk, loopend };
        LLVMAddIncoming(counter, incoming, fromblks, 2);
        LLVMPositionBuilderAtEnd(gen->builder, doneblk);
        return NULL;
    }

    // An integer's bits
    case CountOnesIntrinsic:
    case LeadingZerosIntrinsic:
    case TrailingZerosIntrinsic:
    case RotateLeftIntrinsic:
    case RotateRightIntrinsic:
    case ShlMaskedIntrinsic:
    case ShrMaskedIntrinsic:
        return genlBitIntrinsic(gen, intrinsic->intrinsicFn, type, fnargs);

    // A number's, or a vector's lane by lane
    case AbsIntrinsic:
    case MinIntrinsic:
    case MaxIntrinsic:
    case ClampIntrinsic:
    case FloorIntrinsic:
    case CeilIntrinsic:
    case RoundIntrinsic:
    case FmaIntrinsic:
    case TanIntrinsic:
    case AsinIntrinsic:
    case AcosIntrinsic:
    case AtanIntrinsic:
    case Atan2Intrinsic:
    case ExpIntrinsic:
    case Exp2Intrinsic:
    case LnIntrinsic:
    case Log2Intrinsic:
    case Log10Intrinsic:
    case PowIntrinsic:
    case PowiIntrinsic:
    case HypotIntrinsic:
    case CbrtIntrinsic:
    case TruncIntrinsic:
    case CopysignIntrinsic:
    case SinhIntrinsic:
    case CoshIntrinsic:
    case TanhIntrinsic:
    case IsNanIntrinsic:
    case IsInfiniteIntrinsic:
    case IsFiniteIntrinsic:
        return genlNumberIntrinsic(gen, intrinsic->intrinsicFn, type, fnargs);

    // The two halves of a 64 by 64 bit product, xored. With both operands
    // zero-extended, a 64-bit target does the i128 multiply in one instruction
    case MulFoldIntrinsic: {
        LLVMTypeRef i128 = LLVMIntTypeInContext(gen->context, 128);
        LLVMTypeRef i64 = LLVMInt64TypeInContext(gen->context);
        LLVMValueRef a = LLVMBuildZExt(gen->builder, fnargs[0], i128, "mulfolda");
        LLVMValueRef b = LLVMBuildZExt(gen->builder, fnargs[1], i128, "mulfoldb");
        LLVMValueRef product = LLVMBuildMul(gen->builder, a, b, "mulfoldp");
        LLVMValueRef high = LLVMBuildLShr(gen->builder, product, LLVMConstInt(i128, 64, 0), "mulfoldh");
        return LLVMBuildXor(gen->builder, LLVMBuildTrunc(gen->builder, product, i64, "mulfoldlo"),
            LLVMBuildTrunc(gen->builder, high, i64, "mulfoldhi"), "mulfold");
    }

    // The value, through a compiler-made stack slot that an empty asm, with a
    // side effect and a memory clobber, takes the address of. The optimiser
    // neither folds nor deletes the work that made the value, nor assumes
    // anything of the value read back. A GPU or WebAssembly target keeps the
    // value as it is, the fallback's meaning
    case BlackBoxIntrinsic: {
        if (gen->opt->gpu || gen->opt->wasm)
            return fnargs[0];
        LLVMTypeRef valtype = LLVMTypeOf(fnargs[0]);
        LLVMValueRef slot = genlAlloca(gen, valtype, "blackbox");
        LLVMBuildStore(gen->builder, fnargs[0], slot);
        LLVMTypeRef ptrtype = LLVMTypeOf(slot);
        LLVMTypeRef asmtype = LLVMFunctionType(LLVMVoidTypeInContext(gen->context), &ptrtype, 1, 0);
        static const char constraints[] = "r,~{memory}";
        LLVMValueRef asmfn = LLVMGetInlineAsm(asmtype, "", 0, constraints, sizeof(constraints) - 1,
            1, 0, LLVMInlineAsmDialectATT, 0);
        LLVMBuildCall2(gen->builder, asmtype, asmfn, &slot, 1, "");
        return LLVMBuildLoad2(gen->builder, valtype, slot, "blackbox");
    }

    // A hint to the cache: llvm.prefetch(p, read, high locality, data cache). It
    // is nothing on a GPU or WebAssembly target. The argument was evaluated for
    // its effects before this, so dropping the call drops only the hint
    case PrefetchIntrinsic: {
        if (gen->opt->gpu || gen->opt->wasm)
            return NULL;
        LLVMTypeRef i32 = LLVMInt32TypeInContext(gen->context);
        LLVMValueRef args[4] = { fnargs[0], LLVMConstInt(i32, 0, 0), LLVMConstInt(i32, 3, 0), LLVMConstInt(i32, 1, 0) };
        genlCallLlvmIntrinsic(gen, "llvm.prefetch", LLVMTypeOf(fnargs[0]), args, 4);
        return NULL;
    }

    // A hint that a loop is spinning: x86's pause (llvm.x86.sse2.pause) or
    // AArch64's yield (llvm.aarch64.hint(1)); nothing on a GPU, WebAssembly or
    // any other target
    case SpinHintIntrinsic: {
        if (gen->opt->gpu || gen->opt->wasm)
            return NULL;
        const char *triple = gen->opt->triple;
        const char *name = NULL;
        LLVMValueRef args[1];
        unsigned nargs = 0;
        if (strncmp(triple, "x86_64", 6) == 0 || strncmp(triple, "i386", 4) == 0
            || strncmp(triple, "i686", 4) == 0 || strncmp(triple, "amd64", 5) == 0)
            name = "llvm.x86.sse2.pause";
        else if (strncmp(triple, "aarch64", 7) == 0 || strncmp(triple, "arm64", 5) == 0) {
            name = "llvm.aarch64.hint";
            args[nargs++] = LLVMConstInt(LLVMInt32TypeInContext(gen->context), 1, 0);
        }
        if (name == NULL)
            return NULL;
        unsigned id = LLVMLookupIntrinsicID(name, strlen(name));
        if (id == 0)
            return NULL;
        LLVMValueRef fn = LLVMGetIntrinsicDeclaration(gen->module, id, NULL, 0);
        LLVMBuildCall2(gen->builder, LLVMIntrinsicGetType(gen->context, id, NULL, 0), fn, args, nargs, "");
        return NULL;
    }

    // Whether this processor has a CPU feature: cpuid, asked once (genlCpuFeatures).
    // False on a target that is not x86, and on a GPU or WebAssembly one
    case CpuHasIntrinsic: {
        LLVMTypeRef booltype = genlType(gen, (INode*)boolType);
        const char *triple = gen->opt->triple;
        int index = genlCpuFeatureIndex(fnargs[0]);
        if (index < 0) {
            errorMsgNode((INode*)fndcl, ErrorTargetFeature, "mem.cpuHas takes a constant string, one of %s.", TargetFeatureWords);
            return LLVMConstInt(booltype, 0, 0);
        }
        if (gen->opt->gpu || gen->opt->wasm
            || !(strncmp(triple, "x86_64", 6) == 0 || strncmp(triple, "i386", 4) == 0
                || strncmp(triple, "i686", 4) == 0 || strncmp(triple, "amd64", 5) == 0))
            return LLVMConstInt(booltype, 0, 0);
        LLVMValueRef fn = genlCpuFeatures(gen);
        LLVMValueRef mask = LLVMBuildCall2(gen->builder, LLVMGlobalGetValueType(fn), fn, NULL, 0, "cpufeatures");
        LLVMTypeRef i64 = LLVMInt64TypeInContext(gen->context);
        LLVMValueRef has = LLVMBuildAnd(gen->builder, mask, LLVMConstInt(i64, 1ULL << index, 0), "cpuhas");
        return LLVMBuildICmp(gen->builder, LLVMIntNE, has, LLVMConstInt(i64, 0, 0), "cpuhasbit");
    }

    // The x86 SHA-256 instructions, each over four u32 lanes (<4 x i32>), the
    // arguments in the instruction's own order. They have no meaning on any
    // other target, so there they are refused, here where the target is known
    case Sha256Rnds2Intrinsic:
    case Sha256Msg1Intrinsic:
    case Sha256Msg2Intrinsic: {
        const char *triple = gen->opt->triple;
        const char *name = intrinsic->intrinsicFn == Sha256Rnds2Intrinsic ? "llvm.x86.sha256rnds2"
            : intrinsic->intrinsicFn == Sha256Msg1Intrinsic ? "llvm.x86.sha256msg1" : "llvm.x86.sha256msg2";
        unsigned nargs = intrinsic->intrinsicFn == Sha256Rnds2Intrinsic ? 3 : 2;
        unsigned id = 0;
        if (!gen->opt->gpu && !gen->opt->wasm
            && (strncmp(triple, "x86_64", 6) == 0 || strncmp(triple, "i386", 4) == 0
                || strncmp(triple, "i686", 4) == 0 || strncmp(triple, "amd64", 5) == 0))
            id = LLVMLookupIntrinsicID(name, strlen(name));
        if (id == 0) {
            errorMsgNode((INode*)fndcl, ErrorTargetNeeded,
                "mem.%s is an x86 SHA instruction, and the target %s has none.", &fndcl->namesym->namestr, triple);
            return LLVMGetUndef(LLVMTypeOf(fnargs[0]));
        }
        LLVMValueRef fn = LLVMGetIntrinsicDeclaration(gen->module, id, NULL, 0);
        return LLVMBuildCall2(gen->builder, LLVMIntrinsicGetType(gen->context, id, NULL, 0), fn, fnargs, nargs, "sha");
    }

    // The x86 carry-less multiply, over two <2 x i64>, <4 x i64> or <8 x i64>
    // and an immediate that picks a lane of each in every 128-bit part
    // (intrinsicCallCheck has held it to a constant). Like the SHA instructions
    // it has no meaning on another target
    case ClmulIntrinsic: {
        const char *triple = gen->opt->triple;
        unsigned lanes = LLVMGetVectorSize(LLVMTypeOf(fnargs[0]));
        const char *name = lanes == 8 ? "llvm.x86.pclmulqdq.512"
            : lanes == 4 ? "llvm.x86.pclmulqdq.256" : "llvm.x86.pclmulqdq";
        unsigned id = 0;
        if (!gen->opt->gpu && !gen->opt->wasm
            && (strncmp(triple, "x86_64", 6) == 0 || strncmp(triple, "i386", 4) == 0
                || strncmp(triple, "i686", 4) == 0 || strncmp(triple, "amd64", 5) == 0))
            id = LLVMLookupIntrinsicID(name, strlen(name));
        if (id == 0) {
            errorMsgNode((INode*)fndcl, ErrorTargetNeeded,
                "mem.clmul is an x86 carry-less multiply, and the target %s has none.", triple);
            return LLVMGetUndef(LLVMTypeOf(fnargs[0]));
        }
        LLVMValueRef args[3] = {fnargs[0], fnargs[1],
            LLVMConstInt(LLVMInt8TypeInContext(gen->context), LLVMConstIntGetZExtValue(fnargs[2]), 0)};
        LLVMValueRef fn = LLVMGetIntrinsicDeclaration(gen->module, id, NULL, 0);
        return LLVMBuildCall2(gen->builder, LLVMIntrinsicGetType(gen->context, id, NULL, 0), fn, args, 3, "clmul");
    }

    // A GPU workgroup's barriers (genlgpusync.c): on a GPU an instruction, on
    // the CPU a call to the thread's barrier hook when it has set one.
    // WebAssembly links no conestd, which holds the hook, and runs a kernel one
    // invocation at a time: there each is nothing
    case WorkgroupBarrierIntrinsic:
    case StorageBarrierIntrinsic:
        if (gen->opt->gpu)
            genlGpuBarrier(gen, intrinsic->intrinsicFn == StorageBarrierIntrinsic);
        else if (!gen->opt->wasm)
            genlCpuBarrier(gen, intrinsic->intrinsicFn == StorageBarrierIntrinsic);
        return NULL;

    default:
        errorExit(ExitGen, "Internal error: no generation for declared intrinsic %d", (int)intrinsic->intrinsicFn);
        return NULL;
    }
}

// LLVM's name for a MemOrder: C11's, with 'relaxed' called monotonic
static LLVMAtomicOrdering genlAtomicOrdering(MemOrderKind order) {
    switch (order) {
    case OrderRelaxed: return LLVMAtomicOrderingMonotonic;
    case OrderAcquire: return LLVMAtomicOrderingAcquire;
    case OrderRelease: return LLVMAtomicOrderingRelease;
    case OrderAcqRel:  return LLVMAtomicOrderingAcquireRelease;
    default:           return LLVMAtomicOrderingSequentiallyConsistent;
    }
}

// Expand a call to an atomic intrinsic, the one kind of declared intrinsic
// whose meaning depends on the call as well as the instance: its orderings are
// the constants the call was given, which type check found allowed
// (intrinsicCallCheck), so LLVM is never handed one it would refuse. Each is
// one instruction, aligned as the type is, which a lock-free target does
// indivisibly. A bool is an i1 held in a byte: the instruction acts on the
// byte, into which a bool is written as 0 or 1 and out of which its low bit is
// read, since LLVM's atomics take no i1.
static LLVMValueRef genlAtomicIntrinsic(GenState *gen, FnDclNode *fndcl, FnCallNode *call, LLVMValueRef *fnargs) {
    IntrinsicNode *intrinsic = (IntrinsicNode *)fndcl->value;
    MemOrderKind orders[2];
    intrinsicCallOrders(call, fndcl, orders);
    LLVMAtomicOrdering order = genlAtomicOrdering(orders[0]);
    int isbool = itypeGetTypeDcl(intrinsic->typearg) == (INode*)boolType;
    LLVMTypeRef valtype = genlType(gen, intrinsic->typearg);
    LLVMTypeRef memtype = isbool ? LLVMInt8TypeInContext(gen->context) : valtype;
    unsigned align = LLVMABIAlignmentOfType(gen->datalayout, memtype);
    LLVMValueRef ptr = fnargs[0];
    LLVMValueRef value = NULL;      // the value operand, in memory's type
    if (intrinsic->intrinsicFn != AtomicLoadIntrinsic)
        value = isbool ? LLVMBuildZExt(gen->builder, fnargs[1], memtype, "") : fnargs[1];

    LLVMValueRef result;
    switch (intrinsic->intrinsicFn) {
    case AtomicLoadIntrinsic:
        result = LLVMBuildLoad2(gen->builder, memtype, ptr, "atomicload");
        LLVMSetOrdering(result, order);
        LLVMSetAlignment(result, align);
        genlGpuAtomicSite(gen, result, (INode *)call);
        break;
    case AtomicStoreIntrinsic: {
        LLVMValueRef store = LLVMBuildStore(gen->builder, value, ptr);
        LLVMSetOrdering(store, order);
        LLVMSetAlignment(store, align);
        genlGpuAtomicSite(gen, store, (INode *)call);
        return NULL;
    }
    case AtomicCompareSwapIntrinsic: {
        LLVMValueRef desired = isbool ? LLVMBuildZExt(gen->builder, fnargs[2], memtype, "") : fnargs[2];
        LLVMValueRef cmpxchg = LLVMBuildAtomicCmpXchg(gen->builder, ptr, value, desired,
            order, genlAtomicOrdering(orders[1]), 0);
        LLVMSetAlignment(cmpxchg, align);
        genlGpuAtomicSite(gen, cmpxchg, (INode *)call);
        LLVMValueRef seen = LLVMBuildExtractValue(gen->builder, cmpxchg, 0, "atomicseen");
        if (isbool)
            seen = LLVMBuildTrunc(gen->builder, seen, valtype, "");
        LLVMValueRef swapped = LLVMBuildExtractValue(gen->builder, cmpxchg, 1, "atomicswapped");
        LLVMValueRef tuple = LLVMGetUndef(genlType(gen, ((FnSigNode *)fndcl->vtype)->rettype));
        tuple = LLVMBuildInsertValue(gen->builder, tuple, seen, 0, "");
        return LLVMBuildInsertValue(gen->builder, tuple, swapped, 1, "compareswap");
    }
    default: {
        LLVMAtomicRMWBinOp op;
        switch (intrinsic->intrinsicFn) {
        case AtomicSwapIntrinsic: op = LLVMAtomicRMWBinOpXchg; break;
        case AtomicAddIntrinsic:  op = LLVMAtomicRMWBinOpAdd; break;
        case AtomicSubIntrinsic:  op = LLVMAtomicRMWBinOpSub; break;
        case AtomicAndIntrinsic:  op = LLVMAtomicRMWBinOpAnd; break;
        case AtomicOrIntrinsic:   op = LLVMAtomicRMWBinOpOr; break;
        case AtomicXorIntrinsic:  op = LLVMAtomicRMWBinOpXor; break;
        case AtomicMinIntrinsic:
            op = itypeGetTypeDcl(intrinsic->typearg)->tag == IntNbrTag ? LLVMAtomicRMWBinOpMin : LLVMAtomicRMWBinOpUMin;
            break;
        case AtomicMaxIntrinsic:
            op = itypeGetTypeDcl(intrinsic->typearg)->tag == IntNbrTag ? LLVMAtomicRMWBinOpMax : LLVMAtomicRMWBinOpUMax;
            break;
        default:
            errorUnreachable((INode *)call, "an atomic intrinsic with no generation");
            return NULL;
        }
        result = LLVMBuildAtomicRMW(gen->builder, op, ptr, value, order, 0);
        LLVMSetAlignment(result, align);
        genlGpuAtomicSite(gen, result, (INode *)call);
        break;
    }
    }
    return isbool ? LLVMBuildTrunc(gen->builder, result, valtype, "") : result;
}

// An integer number's '/' and '%' panic where the divisor is zero or, signed,
// where the type's minimum is divided by -1, whose quotient does not fit [Jon 28 Oct],
// as a vector's do (genlDivideCheck). A divisor known not to be zero or -1 needs no
// check, so the common division by a constant generates as it did.
static void genlScalarDivideCheck(GenState *gen, INode *site, int issigned, LLVMValueRef a, LLVMValueRef b) {
    LLVMTypeRef type = LLVMTypeOf(b);
    if (LLVMIsAConstantInt(b)) {
        unsigned long long zext = LLVMConstIntGetZExtValue(b);
        unsigned width = LLVMGetIntTypeWidth(type);
        unsigned long long mask = width >= 64 ? ~0ULL : ((1ULL << width) - 1);
        if (zext != 0 && !(issigned && zext == mask))
            return;
    }
    LLVMValueRef bad = LLVMBuildICmp(gen->builder, LLVMIntEQ, b, LLVMConstNull(type), "divzero");
    if (issigned) {
        unsigned width = LLVMGetIntTypeWidth(type);
        LLVMValueRef minval = LLVMConstInt(type, 1ULL << (width - 1), 0);
        LLVMValueRef negone = LLVMConstInt(type, ~0ULL, 1);
        LLVMValueRef overflow = LLVMBuildAnd(gen->builder,
            LLVMBuildICmp(gen->builder, LLVMIntEQ, a, minval, ""),
            LLVMBuildICmp(gen->builder, LLVMIntEQ, b, negone, ""), "divoverflow");
        bad = LLVMBuildOr(gen->builder, bad, overflow, "divbad");
    }
    LLVMBasicBlockRef panicblk = genlInsertBlock(gen, "panic");
    LLVMBasicBlockRef okblk = genlInsertBlock(gen, "divok");
    LLVMBuildCondBr(gen->builder, bad, panicblk, okblk);
    LLVMPositionBuilderAtEnd(gen->builder, panicblk);
    LLVMTypeRef usize = genlUsize(gen);
    LLVMValueRef what = LLVMBuildSelect(gen->builder, LLVMBuildICmp(gen->builder, LLVMIntEQ, b, LLVMConstNull(type), ""),
        LLVMConstInt(usize, 0, 0), LLVMConstInt(usize, 1, 0), "");
    genlPanic(gen, site, PanicDivide, &what);
    LLVMPositionBuilderAtEnd(gen->builder, okblk);
}

LLVMValueRef genlFnCallInternal(GenState *gen, int dispatch, INode *objfn, uint32_t fnargcnt, LLVMValueRef *fnargs, INode *selftype) {

    // Handle call when we have a derefed pointer to a function: '(*f)(x)', where
    // 'f' is a '&fn' or pointer to one, calls through 'f' itself. Where '*f' is
    // instead a function reference ('f' a '&&fn'), it is called as any other is,
    // below: '*f' is loaded and called through.
    INode *fntype = iexpGetTypeDcl(objfn);
    if (objfn->tag == DerefTag && fntype->tag != RefTag && fntype->tag != PtrTag) {
        INode *fnptr = ((StarNode*)objfn)->vtexp;
        return genlFnPtrCall(gen, genlPointee(((IExpNode*)fnptr)->vtype), genlExpr(gen, fnptr), fnargs, fnargcnt);
    }
    // Handle call when we have a ref or pointer to a function
    if (fntype->tag == RefTag || fntype->tag == PtrTag) {
        return genlFnPtrCall(gen, genlPointee(fntype), genlExpr(gen, objfn), fnargs, fnargcnt);
    }

    // We know at this point that objfn refers to some "named" function
    assert(fntype->tag == FnSigTag);
    // Handle call when first argument (object) is a virtual reference
    if (dispatch == VirtDispatch) {
        // Build code to obtain method's address from object "fat pointer"'s vtable, then call it.
        // The vtable is the one the virtual reference's own trait names.
        if (selftype == NULL)
            errorUnreachable(objfn, "a virtual dispatch not told its receiver's type");
        Vtable *vtable = ((StructNode*)itypeGetTypeDcl(genlPointee(selftype)))->vtable;
        LLVMValueRef fatptr = fnargs[0];
        LLVMValueRef vtablep = LLVMBuildExtractValue(gen->builder, fatptr, 1, "");
        fnargs[0] = LLVMBuildExtractValue(gen->builder, fatptr, 0, "");
        FnDclNode *methdcl = (FnDclNode*)((NameUseNode *)objfn)->dclnode;
        LLVMValueRef vtblmethp = LLVMBuildStructGEP2(gen->builder, vtable->llvmvtable, vtablep, methdcl->vtblidx, &methdcl->namesym->namestr); // **fn
        LLVMValueRef vtblmeth = LLVMBuildLoad2(gen->builder, LLVMStructGetTypeAtIndex(vtable->llvmvtable, methdcl->vtblidx), vtblmethp, "");
        FnDclNode *slot = (FnDclNode*)nodesGet(vtable->methfld, methdcl->vtblidx);
        return LLVMBuildCall2(gen->builder, genlVtableSlotFnType(gen, slot), vtblmeth, fnargs, fnargcnt, "");
    }

    // A function call may be to an intrinsic, or to program-defined code
    NameUseNode *fnuse;
    FnDclNode *fndcl;
    if (objfn->tag == FnDclTag) {
        fnuse = NULL; // Hmmm
        fndcl = (FnDclNode *)objfn;
    }
    else {
        assert(isNameUseNode(objfn) && isExpNode(objfn));
        fnuse = (NameUseNode *)objfn;
        fndcl = (FnDclNode *)fnuse->dclnode;
    }

    // No GPU has the C library: its math is the GPU's own (genlgpu.c)
    if (gen->opt->gpu) {
        LLVMValueRef mathret = genlGpuMath(gen, fndcl, fnargs, fnargcnt);
        if (mathret)
            return mathret;
        // Nothing else of the C library, nor any function defined elsewhere,
        // is there. A kernel's own call is refused where it is written (type
        // checking); this is a call a C binding's inline function makes for
        // the kernel's call of it. Nothing is emitted after an error: the
        // value only lets generation go on to report the rest
        if (flowGpuExternRefused(fndcl, fnargcnt)) {
            errorMsgNode(objfn, ErrorGpuUnavailable, flowGpuExternMsg, &fndcl->namesym->namestr);
            LLVMTypeRef rettype = genlType(gen, ((FnSigNode*)fndcl->vtype)->rettype);
            return LLVMGetTypeKind(rettype) == LLVMVoidTypeKind ? NULL : LLVMGetUndef(rettype);
        }
    }

    if (fndcl->flags & FlagInline) {
        genlUnmadeDefect(fndcl);
        if (gen->opt->gpu)
            genlGpuInlineNote(gen, fndcl);
        // The parameters whose construction waits (genlDeferCall) are for this
        // expansion alone, not for any call its body makes
        GenDeferredNew **deferin = gen->deferin;
        gen->deferin = NULL;
        uint32_t defermark = gen->deferredcnt;
        // For inline functions, first generate call args as local "parameter" variables
        if (fnargcnt > 0) {
            FnSigNode *fnsig = (FnSigNode*)fndcl->vtype;
            uint32_t cnt;
            INode **nodesp;
            uint32_t parmidx = 0;
            for (nodesFor(fnsig->parms, cnt, nodesp)) {
                VarDclNode* var = (VarDclNode*)*nodesp;
                assert(var->tag == VarDclTag);
                // We always alloca in case variable is mutable or we want to take address of its value
                var->llvmvar = genlAlloca(gen, genlType(gen, var->vtype), &var->namesym->namestr);
                genlRootNote(gen, var->llvmvar, var->vtype);
                if (deferin && deferin[parmidx]) {
                    genlDeferredPush(gen, var, deferin[parmidx]);
                    ++fnargs;
                }
                else
                    LLVMBuildStore(gen->builder, *fnargs++, var->llvmvar);
                genlDropFlagBegin(gen, var, DropFlagWhole);
                ++parmidx;
            }
        }

        // Now generate function's block, as if any block, returning block's value
        // (Its locals are the caller's slots, and not described to a debugger)
        ++gen->inlinedepth;
        LLVMValueRef inlined = genlBlock(gen, (BlockNode *)fndcl->value);
        --gen->inlinedepth;
        // A construction that waited must have run where the body wrote it
        for (uint32_t i = defermark; i < gen->deferredcnt; ++i) {
            if (!gen->deferred[i].wait->done)
                errorUnreachable((INode *)fndcl, "an inline function's parameter whose construction never ran");
        }
        gen->deferredcnt = defermark;
        // An inline '@noalias' function has no symbol to carry the attribute: it goes
        // on the call that gives the value, where that value is a call (an indirect
        // one, for a region's 'allocate'). Honors --no-noalias
        if (fndcl->dclinfo.facts & DclNoAlias) {
            if (inlined == NULL || LLVMGetTypeKind(LLVMTypeOf(inlined)) != LLVMPointerTypeKind)
                errorMsgNode((INode*)fndcl, ErrorNoAliasAttr, "'@noalias' says the pointer a function returns is a fresh block, "
                    "so the function must return a pointer or a thin reference: this one returns neither.");
            else if (!LLVMIsACallInst(inlined))
                errorMsgNode((INode*)fndcl, ErrorNoAliasAttr, "'@noalias' on an inline function marks the call that gives its value, "
                    "so the function's value must be a call (the allocation itself); this one's is not.");
            else if (!gen->opt->no_noalias && !gen->opt->gpu)
                LLVMAddCallSiteAttribute(inlined, LLVMAttributeReturnIndex, LLVMCreateEnumAttribute(gen->context,
                    LLVMGetEnumAttributeKindForName("noalias", 7), 0));
        }
        return inlined;
    }

    LLVMValueRef fncallret = NULL;
    switch (fndcl->value? fndcl->value->tag : BlockTag) {
    case BlockTag: {
        // No GPU has conestd: there core's 'panic' records itself as a
        // failed check does (genlgpu.c)
        if (gen->opt->gpu && fnargcnt == 3 && genlIsConePanic(fndcl)) {
            fncallret = genlGpuPanic(gen, fnargs);
            break;
        }
        fncallret = genlFnDclCall(gen, fndcl, genlFnSym(gen, fndcl), fnargs, fnargcnt);
        break;
    }
    case IntrinsicTag: {
        // One declared in Cone is decided by its Cone type, not by an argument
        if (intrinsicIsDeclared(fndcl)) {
            fncallret = genlDeclaredIntrinsic(gen, fndcl, fnargs);
            break;
        }

        // The program's stitched init and final take no argument: each is a
        // call to the function this object builds for it
        int16_t stitched = ((IntrinsicNode *)fndcl->value)->intrinsicFn;
        if (stitched == InitAllIntrinsic || stitched == FinalAllIntrinsic) {
            LLVMValueRef stitchfn = genlStitchFn(gen, stitched);
            fncallret = LLVMBuildCall2(gen->builder, LLVMGlobalGetValueType(stitchfn), stitchfn, NULL, 0, "");
            break;
        }

        // A vector type's load from a slice: the vector it makes is the
        // intrinsic's type argument, since no argument is one
        if (stitched == VecLoadIntrinsic) {
            fncallret = genlVectorLoad(gen, objfn, ((IntrinsicNode *)fndcl->value)->typearg, fnargs);
            break;
        }

        if (stitched == VecGatherIntrinsic) {
            fncallret = genlVectorGather(gen, objfn, ((IntrinsicNode *)fndcl->value)->typearg, fnargs);
            break;
        }

        // A float's encoding: the bit operation on the one argument, whose
        // result type is the signature's
        if (stitched >= FloatBitsIntrinsic && stitched <= FloatSignBitIntrinsic) {
            fncallret = genlFloatBits(gen, stitched, fnargs[0],
                genlType(gen, ((FnSigNode *)fndcl->vtype)->rettype));
            break;
        }

        // Logic to generate depends on type of first argument
        LLVMTypeRef selftyp = LLVMTypeOf(fnargs[0]);
        LLVMTypeKind selftypkind = LLVMGetTypeKind(selftyp);

        // A number's 'cmp' (the three-way comparison written as a method, which
        // a trait's '&Self' requirement meets) takes the other number by
        // reference: read it, then compare as '<=>' does
        if ((stitched == CmpIntrinsic || stitched == SCmpIntrinsic) && selftypkind != LLVMPointerTypeKind
            && LLVMGetTypeKind(LLVMTypeOf(fnargs[1])) == LLVMPointerTypeKind)
            fnargs[1] = LLVMBuildLoad2(gen->builder, selftyp, fnargs[1], "");

        // A vector's operators, math and reductions are LLVM's, over the whole
        // vector; the division and shift edge cases, and the reductions, are
        // genlvector.c's
        if (selftypkind == LLVMVectorTypeKind) {
            fncallret = genlVectorIntrinsic(gen, objfn, ((IntrinsicNode *)fndcl->value)->intrinsicFn, fnargs, fnargcnt);
            break;
        }

        // Pointer intrinsics. What the pointer points at comes from its Cone
        // type, as an LLVM pointer does not say: '++' through a reference to a
        // number adds to it and through one to a pointer steps that pointer,
        // and '+', '-' and a difference step by the size of the pointee.
        if (selftypkind == LLVMPointerTypeKind) {
            int16_t op = ((IntrinsicNode *)fndcl->value)->intrinsicFn;
            LLVMTypeRef ptrToType = NULL;   // The LLVM type the pointer points at
            LLVMTypeKind ptrToKind = LLVMVoidTypeKind;
            LLVMTypeRef stepType = NULL;    // Where that is a pointer, the type it steps over
            int ptrToFloat = 0;             // Whether it is a float of any width, which '++' adds 1.0 to
            if (op != IsTrueIntrinsic && op != EqIntrinsic && op != NeIntrinsic && op != LtIntrinsic
                && op != LeIntrinsic && op != GtIntrinsic && op != GeIntrinsic) {
                if (selftype == NULL)
                    errorUnreachable(objfn, "a pointer intrinsic not told its receiver's type");
                INode *pointee = genlPointee(selftype);
                ptrToType = genlType(gen, pointee);
                ptrToKind = LLVMGetTypeKind(ptrToType);
                ptrToFloat = itypeGetTypeDcl(pointee)->tag == FloatNbrTag;
                // Only a pointee that is itself a reference or pointer has a pointee to
                // step over: a nullable-pointer enum (an Option of a reference, 'Rc' or
                // 'Uni') is an LLVM pointer too, but points at nothing in Cone
                INode *pointeedcl = itypeGetTypeDcl(pointee);
                if (ptrToKind == LLVMPointerTypeKind && (pointeedcl->tag == RefTag || pointeedcl->tag == PtrTag))
                    stepType = genlPointeeType(gen, pointee);
            }
            switch (op) {
                // Comparison
            case IsTrueIntrinsic: fncallret = LLVMBuildIsNotNull(gen->builder, fnargs[0], "isnotnull"); break;
            case EqIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntEQ, fnargs[0], fnargs[1], ""); break;
            case NeIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntNE, fnargs[0], fnargs[1], ""); break;
            case LtIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntULT, fnargs[0], fnargs[1], ""); break;
            case LeIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntULE, fnargs[0], fnargs[1], ""); break;
            case GtIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntUGT, fnargs[0], fnargs[1], ""); break;
            case GeIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntUGE, fnargs[0], fnargs[1], ""); break;
            case IncrIntrinsic: // ++x
            {
                LLVMValueRef val = LLVMBuildLoad2(gen->builder, ptrToType, fnargs[0], "");
                if (ptrToKind == LLVMPointerTypeKind) {
                    LLVMValueRef constone = LLVMConstInt(genlType(gen, (INode*)usizeType), 1, 0);
                    fncallret = LLVMBuildGEP2(gen->builder, stepType, val, &constone, 1, "");
                }
                else if (ptrToFloat)
                    fncallret = LLVMBuildFAdd(gen->builder, val, LLVMConstReal(ptrToType, 1.), "");
                else // LLVMIntegerTypeKind
                    fncallret = LLVMBuildAdd(gen->builder, val, LLVMConstInt(ptrToType, 1, 0), "");
                LLVMBuildStore(gen->builder, fncallret, fnargs[0]);
                break;
            }
            case DecrIntrinsic: // --x
            {
                LLVMValueRef val = LLVMBuildLoad2(gen->builder, ptrToType, fnargs[0], "");
                if (ptrToKind == LLVMPointerTypeKind) {
                    LLVMValueRef constone = LLVMConstInt(genlType(gen, (INode*)usizeType), -1, 1);
                    fncallret = LLVMBuildGEP2(gen->builder, stepType, val, &constone, 1, "");
                }
                else if (ptrToFloat)
                    fncallret = LLVMBuildFSub(gen->builder, val, LLVMConstReal(ptrToType, 1.), "");
                else // LLVMIntegerTypeKind
                    fncallret = LLVMBuildSub(gen->builder, val, LLVMConstInt(ptrToType, 1, 0), "");
                LLVMBuildStore(gen->builder, fncallret, fnargs[0]);
                break;
            }
            case IncrPostIntrinsic: // x++
            {
                fncallret = LLVMBuildLoad2(gen->builder, ptrToType, fnargs[0], "");
                LLVMValueRef val;
                if (ptrToKind == LLVMPointerTypeKind) {
                    LLVMValueRef constone = LLVMConstInt(genlType(gen, (INode*)usizeType), 1, 0);
                    val = LLVMBuildGEP2(gen->builder, stepType, fncallret, &constone, 1, "");
                }
                else if (ptrToFloat)
                    val = LLVMBuildFAdd(gen->builder, fncallret, LLVMConstReal(ptrToType, 1.), "");
                else // LLVMIntegerTypeKind
                    val = LLVMBuildAdd(gen->builder, fncallret, LLVMConstInt(ptrToType, 1, 0), "");
                LLVMBuildStore(gen->builder, val, fnargs[0]);
                break;
            }
            case DecrPostIntrinsic: // x--
            {
                fncallret = LLVMBuildLoad2(gen->builder, ptrToType, fnargs[0], "");
                LLVMValueRef val;
                if (ptrToKind == LLVMPointerTypeKind) {
                    LLVMValueRef constone = LLVMConstInt(genlType(gen, (INode*)usizeType), -1, 1);
                    val = LLVMBuildGEP2(gen->builder, stepType, fncallret, &constone, 1, "");
                }
                else if (ptrToFloat)
                    val = LLVMBuildFSub(gen->builder, fncallret, LLVMConstReal(ptrToType, 1.), "");
                else // LLVMIntegerTypeKind
                    val = LLVMBuildSub(gen->builder, fncallret, LLVMConstInt(ptrToType, 1, 0), "");
                LLVMBuildStore(gen->builder, val, fnargs[0]);
                break;
            }
            case AddIntrinsic: fncallret = LLVMBuildGEP2(gen->builder, ptrToType, fnargs[0], &fnargs[1], 1, ""); break;
            case SubIntrinsic: {
                LLVMValueRef negval = LLVMBuildNeg(gen->builder, fnargs[1], "");
                fncallret = LLVMBuildGEP2(gen->builder, ptrToType, fnargs[0], &negval, 1, "");
                break;
            }
            case DiffIntrinsic: {
                LLVMTypeRef usize = genlType(gen, (INode*)usizeType);
                LLVMValueRef selfint = LLVMBuildPtrToInt(gen->builder, fnargs[0], usize, "");
                LLVMValueRef argint = LLVMBuildPtrToInt(gen->builder, fnargs[1], usize, "");
                LLVMValueRef diff = LLVMBuildSub(gen->builder, selfint, argint, "");
                long long valsize = LLVMABISizeOfType(gen->datalayout, ptrToType);
                fncallret = LLVMBuildSDiv(gen->builder, diff, LLVMConstInt(usize, valsize, 1), "");
                break;
            }
            case AddEqIntrinsic: {
                LLVMValueRef val = LLVMBuildLoad2(gen->builder, ptrToType, fnargs[0], "");
                fncallret = LLVMBuildGEP2(gen->builder, stepType, val, &fnargs[1], 1, "");
                LLVMBuildStore(gen->builder, fncallret, fnargs[0]);
                break;

            }
            case SubEqIntrinsic: {
                LLVMValueRef val = LLVMBuildLoad2(gen->builder, ptrToType, fnargs[0], "");
                LLVMValueRef negval = LLVMBuildNeg(gen->builder, fnargs[1], "");
                fncallret = LLVMBuildGEP2(gen->builder, stepType, val, &negval, 1, "");
                LLVMBuildStore(gen->builder, fncallret, fnargs[0]);
                break;

            }
            }
        }

        // Array reference intrinsics (fatptr is a struct)
        else if (selftypkind == LLVMStructTypeKind) {
            switch (((IntrinsicNode *)fndcl->value)->intrinsicFn) {
            case CountIntrinsic: fncallret = LLVMBuildExtractValue(gen->builder, fnargs[0], 1, "slicecount"); break;

            // Comparison. A slice is a compound pointer -- an address and a
            // length -- so two slices are equal when both words are. 'icmp'
            // takes integers and pointers, not aggregates, so each word is
            // extracted and compared on its own. This is identity, not
            // contents: it is total, O(1), and asks nothing of the element
            // type, which needs no equality of its own.
            case EqIntrinsic:
            case NeIntrinsic:
            {
                int wantEq = ((IntrinsicNode *)fndcl->value)->intrinsicFn == EqIntrinsic;
                LLVMValueRef lptr = LLVMBuildExtractValue(gen->builder, fnargs[0], 0, "");
                LLVMValueRef rptr = LLVMBuildExtractValue(gen->builder, fnargs[1], 0, "");
                LLVMValueRef llen = LLVMBuildExtractValue(gen->builder, fnargs[0], 1, "");
                LLVMValueRef rlen = LLVMBuildExtractValue(gen->builder, fnargs[1], 1, "");
                LLVMIntPredicate pred = wantEq ? LLVMIntEQ : LLVMIntNE;
                LLVMValueRef ptrcmp = LLVMBuildICmp(gen->builder, pred, lptr, rptr, "");
                LLVMValueRef lencmp = LLVMBuildICmp(gen->builder, pred, llen, rlen, "");
                // Equal needs both words to agree; unequal needs either to differ
                fncallret = wantEq
                    ? LLVMBuildAnd(gen->builder, ptrcmp, lencmp, "sliceeq")
                    : LLVMBuildOr(gen->builder, ptrcmp, lencmp, "slicene");
                break;
            }

            // An enum compares for equivalence by its discriminant. Reached only
            // for the payload-free form, where every variant is empty, so the
            // value is the tag and whatever padding the layout added and the tag
            // is the whole of what equality has to ask.
            case TagEqIntrinsic:
            case TagNeIntrinsic:
            {
                int wantEq = ((IntrinsicNode *)fndcl->value)->intrinsicFn == TagEqIntrinsic;
                unsigned tagidx = genlTagFieldIndex(fndcl);
                LLVMValueRef ltag = LLVMBuildExtractValue(gen->builder, fnargs[0], tagidx, "ltag");
                LLVMValueRef rtag = LLVMBuildExtractValue(gen->builder, fnargs[1], tagidx, "rtag");
                fncallret = LLVMBuildICmp(gen->builder, wantEq ? LLVMIntEQ : LLVMIntNE, ltag, rtag, "tagcmp");
                break;
            }
            }
        }

        // Floating point intrinsics
        else if (selftypkind == LLVMFloatTypeKind || selftypkind == LLVMDoubleTypeKind) {
            unsigned long long bitwidth = LLVMSizeOfTypeInBits(gen->datalayout, selftyp);
            switch (((IntrinsicNode *)fndcl->value)->intrinsicFn) {
            case NegIntrinsic: fncallret = LLVMBuildFNeg(gen->builder, fnargs[0], ""); break;
            // Unordered: only 0 and -0 are false, so NaN, which is neither, is true
            case IsTrueIntrinsic: fncallret = LLVMBuildFCmp(gen->builder, LLVMRealUNE, fnargs[0], LLVMConstNull(LLVMTypeOf(fnargs[0])), ""); break;
            case AddIntrinsic: fncallret = LLVMBuildFAdd(gen->builder, fnargs[0], fnargs[1], ""); break;
            case SubIntrinsic: fncallret = LLVMBuildFSub(gen->builder, fnargs[0], fnargs[1], ""); break;
            case MulIntrinsic: fncallret = LLVMBuildFMul(gen->builder, fnargs[0], fnargs[1], ""); break;
            case DivIntrinsic: fncallret = LLVMBuildFDiv(gen->builder, fnargs[0], fnargs[1], ""); break;
            case RemIntrinsic: fncallret = LLVMBuildFRem(gen->builder, fnargs[0], fnargs[1], ""); break;
            // Comparison
            case EqIntrinsic: fncallret = LLVMBuildFCmp(gen->builder, LLVMRealOEQ, fnargs[0], fnargs[1], ""); break;
            // '!=' is unordered, true when either side is a NaN (IEEE); the other compares are ordered
            case NeIntrinsic: fncallret = LLVMBuildFCmp(gen->builder, LLVMRealUNE, fnargs[0], fnargs[1], ""); break;
            case LtIntrinsic: fncallret = LLVMBuildFCmp(gen->builder, LLVMRealOLT, fnargs[0], fnargs[1], ""); break;
            case LeIntrinsic: fncallret = LLVMBuildFCmp(gen->builder, LLVMRealOLE, fnargs[0], fnargs[1], ""); break;
            case GtIntrinsic: fncallret = LLVMBuildFCmp(gen->builder, LLVMRealOGT, fnargs[0], fnargs[1], ""); break;
            case GeIntrinsic: fncallret = LLVMBuildFCmp(gen->builder, LLVMRealOGE, fnargs[0], fnargs[1], ""); break;
            // '<=>' and 'cmp' are IEEE 754 totalOrder: each float's bits as a signed integer
            // key (a negative's other bits flipped), so -NaN < -inf < ... < -0 < +0 < ... < +inf < +NaN
            case CmpIntrinsic:
            {
                LLVMTypeRef inttyp = LLVMIntTypeInContext(gen->context, (unsigned)bitwidth);
                LLVMValueRef signmask = LLVMConstInt(inttyp, bitwidth - 1, 0);
                LLVMValueRef one = LLVMConstInt(inttyp, 1, 0);
                LLVMValueRef keys[2];
                for (int k = 0; k < 2; ++k) {
                    LLVMValueRef bits = LLVMBuildBitCast(gen->builder, fnargs[k], inttyp, "");
                    LLVMValueRef flip = LLVMBuildLShr(gen->builder, LLVMBuildAShr(gen->builder, bits, signmask, ""), one, "");
                    keys[k] = LLVMBuildXor(gen->builder, bits, flip, "totalkey");
                }
                fncallret = genlThreeWay(gen, LLVMBuildICmp(gen->builder, LLVMIntSGT, keys[0], keys[1], ""),
                    LLVMBuildICmp(gen->builder, LLVMIntSLT, keys[0], keys[1], ""));
                break;
            }
            // Intrinsic functions
            case SqrtIntrinsic: 
            {
                char *fnname = bitwidth == 32 ? "llvm.sqrt.f32" : "llvm.sqrt.f64";
                fncallret = genlCallIntrinsicFn(gen, fnname, fnuse, fnargs, fnargcnt);
                break;
            }
            case SinIntrinsic:
            {
                char *fnname = bitwidth == 32 ? "llvm.sin.f32" : "llvm.sin.f64";
                if (genlConeMathName(gen, SinIntrinsic)) {
                    fncallret = genlCallConeMath(gen, "sin", LLVMTypeOf(fnargs[0]), fnargs, 1);
                    break;
                }
                fncallret = genlCallIntrinsicFn(gen, fnname, fnuse, fnargs, fnargcnt);
                break;
            }
            case CosIntrinsic:
            {
                char *fnname = bitwidth == 32 ? "llvm.cos.f32" : "llvm.cos.f64";
                if (genlConeMathName(gen, CosIntrinsic)) {
                    fncallret = genlCallConeMath(gen, "cos", LLVMTypeOf(fnargs[0]), fnargs, 1);
                    break;
                }
                fncallret = genlCallIntrinsicFn(gen, fnname, fnuse, fnargs, fnargcnt);
                break;
            }
            }
        }
        // Signed and Unsigned Integer intrinsics
        else {
            assert(selftypkind == LLVMIntegerTypeKind);
            switch (((IntrinsicNode *)fndcl->value)->intrinsicFn) {

                // Arithmetic
            case NegIntrinsic: fncallret = LLVMBuildNeg(gen->builder, fnargs[0], ""); break;
            case IsTrueIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntNE, fnargs[0], LLVMConstNull(LLVMTypeOf(fnargs[0])), ""); break;
            case AddIntrinsic: fncallret = LLVMBuildAdd(gen->builder, fnargs[0], fnargs[1], ""); break;
            case SubIntrinsic: fncallret = LLVMBuildSub(gen->builder, fnargs[0], fnargs[1], ""); break;
            case MulIntrinsic: fncallret = LLVMBuildMul(gen->builder, fnargs[0], fnargs[1], ""); break;
            case DivIntrinsic: genlScalarDivideCheck(gen, objfn, 0, fnargs[0], fnargs[1]); fncallret = LLVMBuildUDiv(gen->builder, fnargs[0], fnargs[1], ""); break;
            case SDivIntrinsic: genlScalarDivideCheck(gen, objfn, 1, fnargs[0], fnargs[1]); fncallret = LLVMBuildSDiv(gen->builder, fnargs[0], fnargs[1], ""); break;
            case RemIntrinsic: genlScalarDivideCheck(gen, objfn, 0, fnargs[0], fnargs[1]); fncallret = LLVMBuildURem(gen->builder, fnargs[0], fnargs[1], ""); break;
            case SRemIntrinsic: genlScalarDivideCheck(gen, objfn, 1, fnargs[0], fnargs[1]); fncallret = LLVMBuildSRem(gen->builder, fnargs[0], fnargs[1], ""); break;

                // Comparison
            case EqIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntEQ, fnargs[0], fnargs[1], ""); break;
            case NeIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntNE, fnargs[0], fnargs[1], ""); break;
            case LtIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntULT, fnargs[0], fnargs[1], ""); break;
            case SLtIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntSLT, fnargs[0], fnargs[1], ""); break;
            case LeIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntULE, fnargs[0], fnargs[1], ""); break;
            case SLeIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntSLE, fnargs[0], fnargs[1], ""); break;
            case GtIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntUGT, fnargs[0], fnargs[1], ""); break;
            case SGtIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntSGT, fnargs[0], fnargs[1], ""); break;
            case GeIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntUGE, fnargs[0], fnargs[1], ""); break;
            case SGeIntrinsic: fncallret = LLVMBuildICmp(gen->builder, LLVMIntSGE, fnargs[0], fnargs[1], ""); break;
            case CmpIntrinsic:
                fncallret = genlThreeWay(gen, LLVMBuildICmp(gen->builder, LLVMIntUGT, fnargs[0], fnargs[1], ""),
                    LLVMBuildICmp(gen->builder, LLVMIntULT, fnargs[0], fnargs[1], ""));
                break;
            case SCmpIntrinsic:
                fncallret = genlThreeWay(gen, LLVMBuildICmp(gen->builder, LLVMIntSGT, fnargs[0], fnargs[1], ""),
                    LLVMBuildICmp(gen->builder, LLVMIntSLT, fnargs[0], fnargs[1], ""));
                break;

            // Bitwise
            case NotIntrinsic: fncallret = LLVMBuildNot(gen->builder, fnargs[0], ""); break;
            case AndIntrinsic: fncallret = LLVMBuildAnd(gen->builder, fnargs[0], fnargs[1], ""); break;
            case OrIntrinsic: fncallret = LLVMBuildOr(gen->builder, fnargs[0], fnargs[1], ""); break;
            case XorIntrinsic: fncallret = LLVMBuildXor(gen->builder, fnargs[0], fnargs[1], ""); break;
            case ShlIntrinsic:
            case ShrIntrinsic:
            case SShrIntrinsic:
                fncallret = genlShift(gen, ((IntrinsicNode *)fndcl->value)->intrinsicFn, fnargs[0], fnargs[1]);
                break;
            }
        }
        break;
    }
    default:
        errorUnreachable((INode*)fndcl, "a function declaration whose value is neither a block nor an intrinsic");
        break;
    }

    return fncallret;
}

// The arguments of a construction by a declared 'init', evaluated in call
// order into the call's arguments, the first left for the 'self' that
// genlNewFill is handed. A birth among them is rooted as it is made (genlExpr).
LLVMValueRef *genlNewArgs(GenState *gen, FnCallNode *fncall) {
    uint32_t fnargcnt = fncall->args->used + 1;
    LLVMValueRef *fnargs = (LLVMValueRef*)memAllocBlk(fnargcnt * sizeof(LLVMValueRef*));
    genlExprsAcross(gen, fncall->args, fnargs + 1);
    return fnargs;
}

// Call a construction's declared 'init' with 'dest' as its self, the memory it
// fills in place, its arguments already evaluated (genlNewArgs)
void genlNewFill(GenState *gen, FnCallNode *fncall, LLVMValueRef *fnargs, LLVMValueRef dest) {
    fnargs[0] = dest;
    genlFnCallInternal(gen, SimpleDispatch, fncall->objfn, fncall->args->used + 1, fnargs, NULL);
}

// A construction by a declared 'init', 'Point(1, 2)': its arguments are
// evaluated, then the init is called with 'dest' as its self, the memory it
// fills in place -- a local's own or, where the value has no place yet, a
// temporary, whose value is then the construction's. (An allocation's value is
// filled where it was allocated, genlallocref.) A value holding traced
// references starts zeroed and rooted, so a collection its init's allocations
// run finds nulls where nothing is written yet.
static LLVMValueRef genlNew(GenState *gen, FnCallNode *fncall, LLVMValueRef dest) {
    LLVMTypeRef valtype = genlType(gen, fncall->vtype);
    LLVMValueRef *fnargs = genlNewArgs(gen, fncall);
    int temp = dest == NULL;
    if (temp) {
        dest = genlAlloca(gen, valtype, "new");
        genlRootNote(gen, dest, fncall->vtype);
    }
    if (itypeHoldsRooted(fncall->vtype))
        LLVMBuildStore(gen->builder, LLVMConstNull(valtype), dest);
    genlNewFill(gen, fncall, fnargs, dest);
    return temp ? LLVMBuildLoad2(gen->builder, valtype, dest, "") : NULL;
}

// Fill 'dest' with 'exp' in place when it is a construction by a declared
// 'init', returning 1; otherwise 0, and the caller stores the value
int genlNewInto(GenState *gen, INode *exp, LLVMValueRef dest) {
    if (exp->tag != FnCallTag || !(exp->flags & FlagNew))
        return 0;
    genlNew(gen, (FnCallNode*)exp, dest);
    return 1;
}

// ---- A construction built where an inline function puts it ------------------
//
// An inline function that places memory and then moves its parameter into it,
// as a region's 'alloc' does (reserve the room, 'mem.writeRaw(place, value)'),
// would be handed a construction, 'a.alloc(Node(1))', as a value built in a
// temporary of the caller's and copied into the place. Instead the call's
// arguments (the construction's too) are evaluated, as any call's are, and
// the construction itself waits until the function's statement writes its
// parameter: it then runs with the place as its self, as 'mem.writeRaw(p, new
// T(...))' does, and nothing is copied. The function's parameter is a
// 'GenDeferredParm' while its body is generated.
//
// Which parameter waits is decided by what the function does with it
// (genlInlineParm): its one use is the value of a writeRaw that is a statement of
// the function's own block, directly or through the calls and casts of one
// statement, or an argument to another inline function whose parameter waits
// the same way (a function forwarding the value on). Any other use (genlVarSym)
// builds the value in the parameter's own storage at that use.

static FnDclNode *genlCalleeDcl(INode *objfn) {
    if (objfn->tag == FnDclTag)
        return (FnDclNode *)objfn;
    if (isNameUseNode(objfn) && ((NameUseNode *)objfn)->dclnode && ((NameUseNode *)objfn)->dclnode->tag == FnDclTag)
        return (FnDclNode *)((NameUseNode *)objfn)->dclnode;
    return NULL;
}

static int genlInlineParm(FnDclNode *fn, uint32_t idx);

// Does evaluating 'node' use the variable exactly where it is certain to be
// used once -- the value of a writeRaw, or the argument of an inline function
// that is handed it on the same way -- looking only through the calls, casts
// and declarations that are evaluated whenever 'node' is
static int genlStraightUse(INode *node, VarDclNode *var) {
    switch (node->tag) {
    case CastTag:
        return genlStraightUse(((CastNode *)node)->exp, var);
    case ReturnTag:     // A function's last expression is its return
        return ((BreakRetNode *)node)->exp && genlStraightUse(((BreakRetNode *)node)->exp, var);
    case VarDclTag:
        return ((VarDclNode *)node)->value && genlStraightUse(((VarDclNode *)node)->value, var);
    case FnCallTag: {
        FnCallNode *call = (FnCallNode *)node;
        if (call->args == NULL || (call->flags & (FlagNew | FlagVDisp)))
            return 0;
        INode *callee = call->objfn;
        FnDclNode *fn = genlCalleeDcl(callee);
        if (fn == NULL)
            return 0;
        uint32_t i = 0;
        INode **argp;
        uint32_t cnt;
        for (nodesFor(call->args, cnt, argp)) {
            INode *arg = *argp;
            int isvar = isNameUseNode(arg) && isExpNode(arg) && ((NameUseNode *)arg)->dclnode == (INode *)var;
            if (isvar) {
                if (call->args->used == 2 && i == 1 && intrinsicCallIs(call, WriteRawIntrinsic))
                    return 1;
                return genlInlineParm(fn, i);
            }
            if (genlStraightUse(arg, var))
                return 1;
            ++i;
        }
        return 0;
    }
    default:
        return 0;
    }
}

// Does the inline function's parameter 'idx' wait for its construction? It is
// used once in the body, and that use is a statement's write of it (above)
static int genlInlineParm(FnDclNode *fn, uint32_t idx) {
    if (!(fn->flags & FlagInline) || fn->value == NULL || fn->value->tag != BlockTag)
        return 0;
    FnSigNode *sig = (FnSigNode *)fn->vtype;
    if (sig->tag != FnSigTag || idx >= sig->parms->used)
        return 0;
    VarDclNode *var = (VarDclNode *)nodesGet(sig->parms, idx);
    if (var->tag != VarDclTag || var->nuses != 1)
        return 0;
    // The body is left only at its end: a return before the write would leave
    // the construction unbuilt, and unfinalized, on that path
    BlockNode *body = (BlockNode *)fn->value;
    if (body->breaks && body->breaks->used > 0
        && (body->breaks->used > 1 || nodesGet(body->breaks, 0) != nodesLast(body->stmts)))
        return 0;
    INode **stmtp;
    uint32_t cnt;
    for (nodesFor(body->stmts, cnt, stmtp)) {
        if (genlStraightUse(*stmtp, var))
            return 1;
    }
    return 0;
}

// The construction an inline body's parameter is waiting for, or NULL
static GenDeferredNew *genlDeferredFind(GenState *gen, VarDclNode *var) {
    for (uint32_t i = gen->deferredcnt; i-- > 0; ) {
        if (gen->deferred[i].var == var)
            return gen->deferred[i].wait->done ? NULL : gen->deferred[i].wait;
    }
    return NULL;
}

static void genlDeferredPush(GenState *gen, VarDclNode *var, GenDeferredNew *wait) {
    if (gen->deferredcnt == gen->deferredmax) {
        uint32_t newmax = gen->deferredmax ? gen->deferredmax * 2 : 8;
        GenDeferredParm *parms = (GenDeferredParm *)memAllocBlk(newmax * sizeof(GenDeferredParm));
        if (gen->deferredcnt)
            memcpy(parms, gen->deferred, gen->deferredcnt * sizeof(GenDeferredParm));
        gen->deferred = parms;
        gen->deferredmax = newmax;
    }
    gen->deferred[gen->deferredcnt].var = var;
    gen->deferred[gen->deferredcnt++].wait = wait;
}

// A call of an inline function whose parameter waits for its argument, a
// construction by a declared init (or a parameter of the caller's that waits
// itself): the arguments are evaluated, in order, the waiting ones' own
// arguments in their place, and the call is expanded with them waiting. Answers
// 0 with nothing generated when no argument waits.
static int genlDeferCall(GenState *gen, FnCallNode *fncall, int dispatch, LLVMValueRef *result) {
    if (fncall->args == NULL || fncall->args->used == 0 || gen->opt->gpu || gen->seams || (fncall->flags & FlagVDisp))
        return 0;
    FnDclNode *inl = genlCalleeDcl(fncall->objfn);
    if (inl == NULL || !(inl->flags & FlagInline))
        return 0;
    uint32_t n = fncall->args->used;
    uint8_t *waits = (uint8_t *)memAllocBlk(n);
    int anywait = 0;
    for (uint32_t i = 0; i < n; ++i) {
        INode *arg = nodesGet(fncall->args, i);
        waits[i] = 0;
        if (arg->tag == FnCallTag && (arg->flags & FlagNew))
            waits[i] = !itypeHoldsTraced(((FnCallNode *)arg)->vtype) && genlInlineParm(inl, i);
        else if (isNameUseNode(arg) && isExpNode(arg) && ((NameUseNode *)arg)->dclnode->tag == VarDclTag
                 && genlDeferredFind(gen, (VarDclNode *)((NameUseNode *)arg)->dclnode))
            waits[i] = genlInlineParm(inl, i);
        anywait |= waits[i];
    }
    if (!anywait)
        return 0;
    GenDeferredNew **defer = (GenDeferredNew **)memAllocBlk(n * sizeof(GenDeferredNew *));
    LLVMValueRef *fnargs = (LLVMValueRef *)memAllocBlk(n * sizeof(LLVMValueRef));
    for (uint32_t i = 0; i < n; ++i) {
        INode *arg = nodesGet(fncall->args, i);
        defer[i] = NULL;
        if (!waits[i]) {
            fnargs[i] = genlExpr(gen, arg);
            continue;
        }
        fnargs[i] = NULL;
        if (arg->tag == FnCallTag && (arg->flags & FlagNew)) {
            GenDeferredNew *wait = (GenDeferredNew *)memAllocBlk(sizeof(GenDeferredNew));
            wait->ctor = (FnCallNode *)arg;
            wait->initargs = genlNewArgs(gen, (FnCallNode *)arg);
            wait->done = 0;
            defer[i] = wait;
        }
        else {
            defer[i] = genlDeferredFind(gen, (VarDclNode *)((NameUseNode *)arg)->dclnode);
            genlDropFlagUse(gen, arg);
        }
    }
    gen->deferin = defer;
    INode *selftype = ((IExpNode *)nodesGet(fncall->args, 0))->vtype;
    *result = genlFnCallInternal(gen, dispatch, fncall->objfn, n, fnargs, selftype);
    return 1;
}

// ---- Lending a place to a call ----------------------------------------------
//
// An argument passed by value is the language's promise, and a struct passed
// as a pointer (genlAggPassesByPtr) is passed one to a copy, unless the
// permissions prove that nothing can change the argument's own storage until
// the call returns: then the call is handed that storage, with no copy
// (generation.md, "Lending a place to a call"). A wrong lend is a miscompile,
// so every doubt answers no.

static int genlIsUnioncField(FnCallNode *fncall);

// Is every part of an expression evaluated alongside a lent argument unable
// to assign a variable? Only what is built of names, literals, reads,
// borrows, casts, calls and literals of them is; an assignment, a swap, a
// block, an 'if', or anything not listed here is not. A call cannot reach
// the variable: genlLendable lends a variable that may be assigned only
// where nothing in its function borrows it to write (VarLendWritable)
static int genlLendQuiet(INode *node) {
    if (isNameUseNode(node))
        return 1;
    INode **nodesp;
    uint32_t cnt;
    switch (node->tag) {
    case ULitTag: case FLitTag: case NilLitTag: case NullLitTag: case StringLitTag: case SizeofTag:
        return 1;
    case FnCallTag: case ArrIndexTag: case FldAccessTag: case TypeLitTag:
    {
        FnCallNode *call = (FnCallNode *)node;
        if (call->objfn && !genlLendQuiet(call->objfn))
            return 0;
        if (call->args) {
            for (nodesFor(call->args, cnt, nodesp)) {
                if (!genlLendQuiet(*nodesp))
                    return 0;
            }
        }
        return 1;
    }
    case NamedValTag:
        return genlLendQuiet(((NamedValNode *)node)->val);
    case CastTag: case IsTag:
        return genlLendQuiet(((CastNode *)node)->exp);
    case DerefTag:
        return genlLendQuiet(((StarNode *)node)->vtexp);
    case BorrowTag: case ArrayBorrowTag: case AllocateTag:
        return genlLendQuiet(((RefNode *)node)->vtexp);
    case NotLogicTag:
        return genlLendQuiet(((LogicNode *)node)->lexp);
    case DestructTag:
        return genlLendQuiet(((DestructNode *)node)->exp);
    case OrLogicTag: case AndLogicTag:
        return genlLendQuiet(((LogicNode *)node)->lexp) && genlLendQuiet(((LogicNode *)node)->rexp);
    case VTupleTag:
        for (nodesFor(((TupleNode *)node)->elems, cnt, nodesp)) {
            if (!genlLendQuiet(*nodesp))
                return 0;
        }
        return 1;
    case TempTag:
        return genlLendQuiet(((TempNode *)node)->exp);
    default:
        return 0;
    }
}

// May the call 'fncall' be handed the storage of its argument 'argi' itself,
// rather than a copy? Every case is written out, and anything not named here
// is copied:
//
// - the argument is a struct, tuple or array passed as a pointer
//   (genlAggPassesByPtr), whose type nothing finalizes and which holds no
//   traced reference;
// - it is a variable, or a field, tuple element or array element of one at
//   any depth, never through a reference or a pointer: what a reference
//   reaches may be freed or written by another argument (a 'mut' slice's
//   element, or an 'imm' reference whose owner a later argument moves into a
//   call that drops it);
// - the variable is a local or a parameter, never a global or a static, and
//   never a match's binding sharing another variable's storage;
// - flow saw its whole function, and nothing there borrows it, or a part of
//   it, to write, nor makes a raw pointer of a borrow of it (VarLendWritable):
//   so no '&mut' route to it is passed in this call or held anywhere;
// - a 'let' variable is then lent. One the program may assign is lent only
//   when no other argument of the call, nor the callee's expression, could
//   assign it (genlLendQuiet), since those may be evaluated after it.
static int genlLendable(GenState *gen, FnCallNode *fncall, uint32_t argi) {
    INode *arg = nodesGet(fncall->args, argi);
    INode *type = ((IExpNode *)arg)->vtype;
    INode *typedcl = itypeGetTypeDcl(type);
    if (typedcl->tag != StructTag && typedcl->tag != TTupleTag && typedcl->tag != ArrayTag)
        return 0;
    if ((typedcl->flags & NullablePtr) || itypeNeedsFinal(type) || itypeHoldsTraced(type))
        return 0;
    if (!genlAggPassesByPtr(gen, genlType(gen, type)))
        return 0;
    INode *place = arg;
    while (1) {
        if (isNameUseNode(place) && isExpNode(place)) {
            VarDclNode *var = (VarDclNode *)((NameUseNode *)place)->dclnode;
            if (var == NULL || var->tag != VarDclTag || var->scope == 0 || (var->flags & FlagStatic)
                    || var->llvmvar == NULL || flowMatchInPlace(var))
                return 0;
            if (!(var->flowlend & VarLendSeen) || (var->flowlend & VarLendWritable))
                return 0;
            if (var->perm && !(permGetFlags(var->perm) & MayWrite))
                return 1;
            // A variable the program may assign: no other part of the call may
            if (!genlLendQuiet(fncall->objfn))
                return 0;
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(fncall->args, cnt, nodesp)) {
                if (*nodesp != arg && !genlLendQuiet(*nodesp))
                    return 0;
            }
            return 1;
        }
        switch (place->tag) {
        case FldAccessTag:
        {
            FnCallNode *access = (FnCallNode *)place;
            INode *objtype = iexpGetTypeDcl(access->objfn);
            if ((place->flags & FlagBorrow) || (objtype->tag != StructTag && objtype->tag != TTupleTag)
                    || (objtype->flags & NullablePtr) || genlIsUnioncField(access))
                return 0;
            if (!isNameUseNode(access->methfld) && access->methfld->tag != ULitTag)
                return 0;
            place = access->objfn;
            break;
        }
        case ArrIndexTag:
        {
            FnCallNode *access = (FnCallNode *)place;
            if ((place->flags & (FlagBorrow | FlagRange)) || iexpGetTypeDcl(access->objfn)->tag != ArrayTag)
                return 0;
            place = access->objfn;
            break;
        }
        default:
            return 0;
        }
    }
}

// Does the call keep Cone's convention, so that an argument it takes as a
// pointer may be lent? Not on a GPU target, where nothing is passed as a
// pointer; not in a split method, whose arguments may wait in flight across
// a seam; not to an inline function, an intrinsic, or a C-named function,
// which keeps C's ABI (genlcabi.c). A call through a '&fn', a pointer or a
// vtable takes Cone's convention, as every one does (genlAggCopies)
static int genlCallLends(GenState *gen, FnCallNode *fncall) {
    if (gen->opt->gpu || gen->seams || fncall->args == NULL || fncall->args->used == 0)
        return 0;
    INode *objfn = fncall->objfn;
    if (objfn->tag == DerefTag || (fncall->flags & FlagVDisp))
        return 1;
    INode *fntype = iexpGetTypeDcl(objfn);
    if (fntype->tag == RefTag || fntype->tag == PtrTag)
        return 1;
    FnDclNode *fndcl;
    if (objfn->tag == FnDclTag)
        fndcl = (FnDclNode *)objfn;
    else if (isNameUseNode(objfn) && ((NameUseNode *)objfn)->dclnode && ((NameUseNode *)objfn)->dclnode->tag == FnDclTag)
        fndcl = (FnDclNode *)((NameUseNode *)objfn)->dclnode;
    else
        return 0;
    if ((fndcl->flags & FlagInline) || (fndcl->value && fndcl->value->tag != BlockTag) || genlIsCAbiFn(fndcl))
        return 0;
    return 1;
}

// The call's arguments, in order: each lent place's storage loaded where it
// is and marked so (GenlLendMark), for genlAggCopies to hand the call its
// address; every other argument's value
static void genlArgsLending(GenState *gen, FnCallNode *fncall, LLVMValueRef *fnargs) {
    INode **nodesp;
    uint32_t cnt;
    uint32_t i = 0;
    for (nodesFor(fncall->args, cnt, nodesp)) {
        if (genlLendable(gen, fncall, i)) {
            INode *type = ((IExpNode *)*nodesp)->vtype;
            LLVMValueRef addr = genlAddr(gen, *nodesp);
            fnargs[i] = LLVMBuildLoad2(gen->builder, genlType(gen, type), addr, "lent");
            genlMark(gen, fnargs[i], GenlLendMark);
        }
        else
            fnargs[i] = genlExpr(gen, *nodesp);
        ++i;
    }
}

// Generate a function call, including special intrinsics
LLVMValueRef genlFnCall(GenState *gen, FnCallNode *fncall) {
    if (fncall->flags & FlagNew)
        return genlNew(gen, fncall, NULL);

    int dispatch;
    if (fncall->flags & FlagVDisp)
        dispatch = VirtDispatch;
    else
        dispatch = SimpleDispatch;

    INode *objfn = fncall->objfn;

    // 'srcFile()' and 'srcLine()' answer where the call is: a constant each
    switch (intrinsicSrcKind((INode*)fncall)) {
    case SrcFileIntrinsic: {
        size_t len;
        char *file = genlSrcFileName((INode*)fncall, &len);
        return genlSrcFileSlice(gen, file, len);
    }
    case SrcLineIntrinsic:
        return LLVMConstInt(LLVMInt32TypeInContext(gen->context), fncall->linenbr, 0);
    default:
        break;
    }

    // 'mem.writeRaw[T](p, T(...))' by a declared init fills p in place: the
    // init runs with p as its self, as an allocation's value is filled
    // (genlallocref), so what the init does with its self's address -- an
    // actor's init sending through its own handle -- reaches where the value
    // stays. The pointer is evaluated first, then the construction's
    // arguments, as for any call
    if (fncall->args->used == 2 && intrinsicCallIs(fncall, WriteRawIntrinsic)) {
        INode *value = nodesGet(fncall->args, 1);
        if (value->tag == FnCallTag && (value->flags & FlagNew)) {
            LLVMValueRef dest = genlExpr(gen, nodesGet(fncall->args, 0));
            genlNewInto(gen, value, dest);
            return NULL;
        }
        // The parameter of an inline function whose construction waits for
        // this write: it runs here, its arguments already evaluated
        if (isNameUseNode(value) && isExpNode(value) && ((NameUseNode *)value)->dclnode->tag == VarDclTag) {
            GenDeferredNew *wait = genlDeferredFind(gen, (VarDclNode *)((NameUseNode *)value)->dclnode);
            if (wait) {
                LLVMValueRef dest = genlExpr(gen, nodesGet(fncall->args, 0));
                genlNewFill(gen, wait->ctor, wait->initargs, dest);
                wait->done = 1;
                genlDropFlagUse(gen, value);
                return NULL;
            }
        }
    }

    // An inline function that writes its parameter into memory it has placed
    // is handed a construction as it is, to build there (genlDeferCall)
    LLVMValueRef deferred;
    if (genlDeferCall(gen, fncall, dispatch, &deferred))
        return deferred;

    // Get count and Valuerefs for all the arguments to pass to the function
    uint32_t fnargcnt = fncall->args->used;
    LLVMValueRef *fnargs = (LLVMValueRef*)memAllocBlk(fnargcnt * sizeof(LLVMValueRef*));
    // An async generator's step taken again after a wait (genlawait.c): the
    // receiver and the wake are made, and no input, which the body, mid-way,
    // does not read
    if (gen->restep && gen->restep->exp == (INode *)fncall) {
        for (uint32_t i = 0; i < fnargcnt; ++i) {
            INode *arg = nodesGet(fncall->args, i);
            fnargs[i] = i == 0 || i == fnargcnt - 1 ? genlExpr(gen, arg)
                : LLVMConstNull(genlType(gen, ((IExpNode *)arg)->vtype));
        }
    }
    else if (genlCallLends(gen, fncall))
        genlArgsLending(gen, fncall, fnargs);
    else
        genlExprsAcross(gen, fncall->args, fnargs);

    // An atomic intrinsic reads its orderings from the call's own arguments
    FnDclNode *atomic = intrinsicAtomicCallee(fncall);
    if (atomic)
        return genlAtomicIntrinsic(gen, atomic, fncall, fnargs);

    INode *selftype = fnargcnt > 0 ? ((IExpNode*)nodesGet(fncall->args, 0))->vtype : NULL;
    return genlFnCallInternal(gen, dispatch, objfn, fnargcnt, fnargs, selftype);
}

// A float converted to an integer type saturates (Bug 43): a value too large
// gives the type's top, one too small its bottom (0 for an unsigned type), a
// NaN 0, so no value is poison. val may be a scalar or a vector. That is LLVM's
// fptosi.sat / fptoui.sat, except where it cannot be had or costs more than
// compares and selects around a plain conversion that sees only in-range
// values, which give the same answers:
//  - a Vulkan shader cannot have it (it lowers to SPIR-V's
//    SaturatedConversion, an OpenCL Kernel capability);
//  - x86's back end splits it over a vector into one scalar convert a lane,
//    where the plain conversion into lanes of 32 bits or fewer is packed. Into
//    64-bit lanes SSE has no packed convert, and wasm's and AArch64's converts
//    saturate by themselves, so those keep the intrinsic, as a scalar does.
// The compares are against the float value of each bound, never a clamp to it
// (i32's top is not an f32). The bounds are powers of two, so exact in any
// float wide enough to hold them; one it cannot (f16 against 2^16) becomes
// infinity, and the value is never past it.
LLVMValueRef genlFloatToInt(GenState *gen, LLVMValueRef val, LLVMTypeRef to, int issigned) {
    LLVMTypeRef valtype = LLVMTypeOf(val);
    int isvec = LLVMGetTypeKind(valtype) == LLVMVectorTypeKind;
    const char *triple = gen->opt->triple;
    int selects = gen->opt->gpu
        || (isvec && LLVMGetIntTypeWidth(LLVMGetElementType(to)) <= 32
            && (strncmp(triple, "x86_64", 6) == 0 || strncmp(triple, "i386", 4) == 0
                || strncmp(triple, "i686", 4) == 0 || strncmp(triple, "amd64", 5) == 0));
    if (!selects) {
        char *name = issigned ? "llvm.fptosi.sat" : "llvm.fptoui.sat";
        LLVMTypeRef types[2] = {to, valtype};
        unsigned id = LLVMLookupIntrinsicID(name, strlen(name));
        LLVMValueRef fn = LLVMGetIntrinsicDeclaration(gen->module, id, types, 2);
        return LLVMBuildCall2(gen->builder, LLVMIntrinsicGetType(gen->context, id, types, 2), fn, &val, 1, "");
    }
    LLVMBuilderRef bld = gen->builder;
    unsigned lanes = isvec ? LLVMGetVectorSize(valtype) : 0;
    LLVMTypeRef ftype = isvec ? LLVMGetElementType(valtype) : valtype;
    LLVMTypeRef itype = isvec ? LLVMGetElementType(to) : to;
    unsigned bits = LLVMGetIntTypeWidth(itype);
    // Float constants and int constants, splatted over a vector
    double top = ldexp(1.0, issigned ? bits - 1 : bits);
    double bottom = issigned ? -top : 0.0;
    LLVMValueRef fhi = LLVMConstReal(ftype, top), flo = LLVMConstReal(ftype, bottom), fzero = LLVMConstReal(ftype, 0.0);
    LLVMValueRef imax = LLVMConstInt(itype, issigned ? (bits == 64 ? 0x7FFFFFFFFFFFFFFFULL : (1ULL << (bits - 1)) - 1)
        : (bits == 64 ? ~0ULL : (1ULL << bits) - 1), 0);
    LLVMValueRef imin = LLVMConstInt(itype, issigned ? (1ULL << (bits - 1)) : 0, 0);
    if (isvec) {
        LLVMValueRef *cs = (LLVMValueRef*)malloc(lanes * sizeof(LLVMValueRef));
        LLVMValueRef *all[6] = {&fhi, &flo, &fzero, &imax, &imin, NULL};
        for (int k = 0; all[k]; ++k) {
            for (unsigned i = 0; i < lanes; ++i)
                cs[i] = *all[k];
            *all[k] = LLVMConstVector(cs, lanes);
        }
        free(cs);
    }
    LLVMValueRef big = LLVMBuildFCmp(bld, LLVMRealOGE, val, fhi, "satbig");
    LLVMValueRef small = LLVMBuildFCmp(bld, LLVMRealOLT, val, flo, "satsmall");
    LLVMValueRef inrange = LLVMBuildAnd(bld, LLVMBuildFCmp(bld, LLVMRealOGE, val, flo, ""),
        LLVMBuildFCmp(bld, LLVMRealOLT, val, fhi, ""), "satin");
    LLVMValueRef safe = LLVMBuildSelect(bld, inrange, val, fzero, "satsafe");
    LLVMValueRef conv = issigned ? LLVMBuildFPToSI(bld, safe, to, "") : LLVMBuildFPToUI(bld, safe, to, "");
    conv = LLVMBuildSelect(bld, big, imax, conv, "");
    return LLVMBuildSelect(bld, small, imin, conv, "sat");
}

// A number converted to a char: the number if it is a code point, otherwise
// U+FFFD, the replacement character. A code point is at most 0x10FFFF and not a
// surrogate (0xD800 to 0xDFFF). A signed number is widened by sign, so a
// negative one is past the top; a float is converted as an integer is
// (saturating), and a NaN is no code point. A u8 or bool is always one.
static LLVMValueRef genlNumberToChar(GenState *gen, LLVMValueRef val, INode *fromtype, LLVMTypeRef to) {
    LLVMBuilderRef bld = gen->builder;
    LLVMTypeRef i64 = LLVMInt64TypeInContext(gen->context);
    LLVMValueRef nan = NULL;
    if (fromtype->tag == FloatNbrTag) {
        nan = LLVMBuildFCmp(bld, LLVMRealUNO, val, val, "isnan");
        val = genlFloatToInt(gen, val, i64, 1);
    }
    else if (fromtype->tag == UintNbrTag && ((NbrNode*)fromtype)->bits <= 8)
        return LLVMBuildZExt(bld, val, to, "");
    else if (fromtype->tag == IntNbrTag)
        val = LLVMBuildSExt(bld, val, i64, "");
    else if (((NbrNode*)fromtype)->bits < 64)
        val = LLVMBuildZExt(bld, val, i64, "");
    LLVMValueRef intop = LLVMBuildICmp(bld, LLVMIntULE, val, LLVMConstInt(i64, 0x10FFFF, 0), "");
    LLVMValueRef nosurrogate = LLVMBuildICmp(bld, LLVMIntUGE,
        LLVMBuildSub(bld, val, LLVMConstInt(i64, 0xD800, 0), ""), LLVMConstInt(i64, 0x800, 0), "");
    LLVMValueRef valid = LLVMBuildAnd(bld, intop, nosurrogate, "");
    if (nan)
        valid = LLVMBuildAnd(bld, valid, LLVMBuildNot(bld, nan, ""), "");
    return LLVMBuildSelect(bld, valid, LLVMBuildTrunc(bld, val, to, ""), LLVMConstInt(to, 0xFFFD, 0), "codepoint");
}

// Generate a value converted to another type
// - Numbers to another number (extending or truncating)
// - Number or ref/ptr to true/false
// - Array ref to ptr or size
LLVMValueRef genlConvert(GenState *gen, INode* exp, INode* to, int partial) {
    INode *fromtype = iexpGetTypeDcl(exp);
    INode *totype = itypeGetTypeDcl(to);
    LLVMValueRef genexp = genlExpr(gen, exp);

    // Converting to bool asks what the 'isTrue' intrinsic asks of a condition:
    // is a reference or pointer non-null, is an integer non-zero, is a float
    // neither 0 nor -0 (NaN is true). bool is a 1-bit UintNbrTag, so without
    // this the number cases below would keep the low bit ('trunc': 2 was false)
    // and turn a float into an integer first (0.5 was false), and would read
    // NbrNode fields off a RefNode/StarNode and emit a 'trunc' of a pointer.
    if (totype == (INode*)boolType) {
        if (fromtype->tag == RefTag || fromtype->tag == PtrTag)
            return LLVMBuildIsNotNull(gen->builder, genexp, "isnotnull");
        if (fromtype->tag == FloatNbrTag)
            return LLVMBuildFCmp(gen->builder, LLVMRealUNE, genexp, LLVMConstNull(LLVMTypeOf(genexp)), "istrue");
        return LLVMBuildICmp(gen->builder, LLVMIntNE, genexp, LLVMConstNull(LLVMTypeOf(genexp)), "istrue");
    }

    // Handle number to number casts, depending on relative size and encoding format
    switch (totype->tag) {

    case UintNbrTag:
        if (totype == (INode*)charType && fromtype != (INode*)charType)
            return genlNumberToChar(gen, genexp, fromtype, genlType(gen, totype));
        if (fromtype->tag == FloatNbrTag)
            return genlFloatToInt(gen, genexp, genlType(gen, totype), 0);
        else if (((NbrNode*)totype)->bits < ((NbrNode*)fromtype)->bits)
            return LLVMBuildTrunc(gen->builder, genexp, genlType(gen, totype), "");
        else /* if (((NbrNode*)totype)->bits >((NbrNode*)fromtype)->bits) */
            return LLVMBuildZExt(gen->builder, genexp, genlType(gen, totype), "");

    case IntNbrTag:
        if (fromtype->tag == FloatNbrTag)
            return genlFloatToInt(gen, genexp, genlType(gen, totype), 1);
        else if (((NbrNode*)totype)->bits < ((NbrNode*)fromtype)->bits)
            return LLVMBuildTrunc(gen->builder, genexp, genlType(gen, totype), "");
        else /*if (((NbrNode*)totype)->bits >((NbrNode*)fromtype)->bits) */ {
            if (fromtype->tag == IntNbrTag)
                return LLVMBuildSExt(gen->builder, genexp, genlType(gen, totype), "");
            else
                return LLVMBuildZExt(gen->builder, genexp, genlType(gen, totype), "");
        }

    case FloatNbrTag:
        if (fromtype->tag == IntNbrTag)
            return LLVMBuildSIToFP(gen->builder, genexp, genlType(gen, totype), "");
        else if (fromtype->tag == UintNbrTag)
            return LLVMBuildUIToFP(gen->builder, genexp, genlType(gen, totype), "");
        else if (((NbrNode*)totype)->bits < ((NbrNode*)fromtype)->bits)
            return LLVMBuildFPTrunc(gen->builder, genexp, genlType(gen, totype), "");
        else if (((NbrNode*)totype)->bits >((NbrNode*)fromtype)->bits)
            return LLVMBuildFPExt(gen->builder, genexp, genlType(gen, totype), "");
        else
            return genexp;

    case StructTag:
    {
        // LLVM does not bitcast structs, so this store/load hack gets around that problem.
        // genlAlloca puts it in the entry block: a mid-block alloca inside a loop
        // is a new frame slot per iteration, which mem2reg does not promote.
        LLVMValueRef tempspaceptr = genlAlloca(gen, genlType(gen, fromtype), "");
        LLVMValueRef store = LLVMBuildStore(gen->builder, genexp, tempspaceptr);
        LLVMValueRef castptr = LLVMBuildBitCast(gen->builder, tempspaceptr, LLVMPointerType(genlType(gen, totype), 0), "");
        return LLVMBuildLoad2(gen->builder, genlType(gen, totype), castptr, "");
    }

    case RefTag:
    {
        // extract object pointer from fat pointer
        if (fromtype->tag == VirtRefTag) {
            LLVMValueRef ptr = LLVMBuildExtractValue(gen->builder, genexp, 0, "ref");
            return LLVMBuildBitCast(gen->builder, ptr, genlType(gen, totype), "");
        }
        else if (fromtype->tag == RefTag)
            return LLVMBuildBitCast(gen->builder, genexp, genlType(gen, totype), "");
        else {
            // castTypeCheck accepts a reference target from a virtual reference
            // or another reference and nothing else. A pointer source used to
            // reach here through a fall-through in that table.
            errorUnreachable(exp, "a conversion to a reference from something that is not one");
            return NULL;
        }
    }

    case ArrayRefTag:
    {
        // Convert ref-to-array into arrayref
        if (fromtype->tag == RefTag) {
            // The reference may name its array through an alias
            ArrayNode *arraytype = (ArrayNode*)itypeGetTypeDcl(((RefNode *)fromtype)->vtexp);
            assert(arraytype->tag == ArrayTag);
            LLVMValueRef aref = LLVMGetUndef(genlType(gen, totype));
            LLVMValueRef size = LLVMConstInt(genlUsize(gen), arrayDim1((INode*)arraytype), 0);
            LLVMTypeRef elemtype = genlType(gen, nodesGet(arraytype->elems, 0));
            LLVMTypeRef recasttype = LLVMPointerType(elemtype, 0);
            LLVMValueRef genexpcast = LLVMBuildBitCast(gen->builder, genexp, recasttype, "");
            aref = LLVMBuildInsertValue(gen->builder, aref, genexpcast, 0, "arrayp");
            aref = LLVMBuildInsertValue(gen->builder, aref, size, 1, "size");
            return aref;
        }
        else {
            // The only thing that builds a conversion to a slice is the
            // coercion from a ref-to-array
            errorUnreachable(exp, "a conversion to a slice reference from something that is not a reference");
            return NULL;
        }
    }

    case VirtRefTag:
    {
        // Build a fat ptr whose vtable maps the fromtype struct to the totype trait
        assert(fromtype->tag == RefTag);
        StructNode *trait = (StructNode*)itypeGetTypeDcl(((RefNode*)totype)->vtexp);
        StructNode *strnode = (StructNode*)itypeGetTypeDcl(((RefNode*)fromtype)->vtexp);
        Vtable *vtable = ((StructNode*)trait)->vtable;
        // Built whole, implementers' globals included, which type generation
        // may still hold back (genlVtable)
        genlVtable(gen, vtable);

        LLVMValueRef vtablep = NULL;
        // A plain function: its code pointer is the data, and the vtable's one
        // slot a stub that calls it
        if (strnode->tag == FnSigTag)
            vtablep = genlFnStubVtable(gen, vtable);
        else if (!(strnode->flags & TraitType)) {
            VtableImpl *impl;
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(vtable->impl, cnt, nodesp)) {
                impl = (VtableImpl*)*nodesp;
                if (impl->structdcl == (INode*)strnode) {
                    vtablep = impl->llvmvtablep;
                    break;
                }
            }
            // Every reachable coercion registers its implementation during type
            // check, so a miss means an invariant broke rather than bad source.
            if (vtablep == NULL)
                errorExit(ExitGen, "No vtable implementation registered for this struct");
        }
        else {
            // Which variant the reference points at is in the tag, and the tag is
            // what selects the vtable.
            //
            // The list 'structMakeVtable' prewired is in 'derived' order, so where
            // the tag values are that order the tag indexes it directly, which is
            // one load. A pinned tag value breaks that -- 'Red = 0xFF0000' would
            // index four million entries past the end -- so the sparse case
            // compares instead, one select per variant, which costs code at the
            // coercion rather than a table proportional to the largest value.
            INode **nodesp;
            uint32_t cnt;
            for (nodelistFor(&strnode->fields, cnt, nodesp)) {
                if (!((*nodesp)->flags & IsTagField))
                    continue;
                FieldDclNode *tagnode = (FieldDclNode*)*nodesp;
                LLVMValueRef val = LLVMBuildStructGEP2(gen->builder, genlType(gen, (INode*)strnode), genexp, tagnode->index, "tagref");
                val = LLVMBuildLoad2(gen->builder, genlType(gen, tagnode->vtype), val, "tag");
                // Only the enum's own vtable list is in 'derived' order. Another
                // trait's lists implementations as coercions registered them,
                // so there the variant's is found by comparison.
                if (trait == strnode && genlTagsIndexVtables(strnode)) {
                    LLVMValueRef indexes[2];
                    indexes[0] = LLVMConstInt(genlUsize(gen), 0, 0);
                    indexes[1] = val;
                    vtablep = LLVMBuildGEP2(gen->builder, LLVMGlobalGetValueType(vtable->llvmvtables), vtable->llvmvtables, indexes, 2, "");
                    vtablep = LLVMBuildLoad2(gen->builder, LLVMPointerType(vtable->llvmvtable, 0), vtablep, "");
                }
                else
                    vtablep = genlVtableForTag(gen, vtable, strnode, val, tagnode, partial);
            }
            if (vtablep == NULL)
                errorExit(ExitGen, "Virtual reference source trait has no tag field");
        }
        LLVMValueRef vref = LLVMGetUndef(genlType(gen, totype));
        LLVMTypeRef vptr = LLVMPointerType(LLVMInt8TypeInContext(gen->context), 0);
        LLVMValueRef ptr = LLVMBuildBitCast(gen->builder, genexp, vptr, "");
        vref = LLVMBuildInsertValue(gen->builder, vref, ptr, 0, "vptr");
        vref = LLVMBuildInsertValue(gen->builder, vref, vtablep, 1, "vptr");
        return vref;
    }

    case PtrTag:
        if (fromtype->tag == ArrayRefTag)
            return LLVMBuildExtractValue(gen->builder, genexp, 0, "sliceptr");
        else
            return LLVMBuildBitCast(gen->builder, genexp, genlType(gen, totype), "");

    default:
        // A struct destination cannot reach here: StructTag is a case above.
        return LLVMBuildBitCast(gen->builder, genexp, genlType(gen, totype), "");
    }
}

static FieldDclNode *genlTagField(StructNode *structtype);

// Reinterpret a value as if it were another type
LLVMValueRef genlRecast(GenState *gen, INode* exp, INode* to) {
    INode *totype = itypeGetTypeDcl(to);
    LLVMValueRef genexp = genlExpr(gen, exp);
    // An array is an aggregate too: an array of variants wanted as an array of
    // their enum ('Array[None[T], 4]' as 'Array[Option[T], 4]') is a subtype reinterpreted
    // here, and LLVM bitcasts no array. Where the two arrays are one LLVM type
    // the value is already what is wanted.
    if (totype->tag == ArrayTag && LLVMTypeOf(genexp) == genlType(gen, totype))
        return genexp;
    // In a global's initializer, which has no memory to reinterpret a value through,
    // a constant struct wanted as another struct of the same fields, a payload-less
    // variant as its enum, is that constant re-typed (litIsEnumVariant)
    if (gen->fn == NULL && totype->tag == StructTag && LLVMIsConstant(genexp)
        && genlType(gen, totype) == LLVMTypeOf(genexp))
        return genexp;
    if (gen->fn == NULL && totype->tag == StructTag && LLVMIsConstant(genexp) && LLVMGetTypeKind(LLVMTypeOf(genexp)) == LLVMStructTypeKind
        && LLVMGetTypeKind(genlType(gen, totype)) == LLVMStructTypeKind) {
        LLVMTypeRef tollvm = genlType(gen, totype);
        unsigned nfields = LLVMCountStructElementTypes(tollvm);
        if (LLVMCountStructElementTypes(LLVMTypeOf(genexp)) == nfields) {
            LLVMValueRef *elems = (LLVMValueRef *)memAllocBlk((nfields ? nfields : 1) * sizeof(LLVMValueRef));
            int same = 1;
            for (unsigned i = 0; i < nfields; ++i) {
                elems[i] = LLVMGetAggregateElement(genexp, i);
                if (elems[i] == NULL || LLVMTypeOf(elems[i]) != LLVMStructGetTypeAtIndex(tollvm, i))
                    same = 0;
            }
            if (same)
                return LLVMConstNamedStruct(tollvm, elems, nfields);
        }
        // A payload-less variant of an enum with variants that hold values: the enum is
        // wider than the variant, so the constant is built at the enum's own layout,
        // every field zero but the tag, which is the variant's.
        INode *fromdcl = ((IExpNode*)exp)->vtype ? itypeGetTypeDcl(((IExpNode*)exp)->vtype) : NULL;
        FieldDclNode *fromtag = fromdcl && fromdcl->tag == StructTag ? genlTagField((StructNode*)fromdcl) : NULL;
        FieldDclNode *totag = genlTagField((StructNode*)totype);
        if (fromtag && totag) {
            LLVMValueRef tagval = LLVMGetAggregateElement(genexp, fromtag->index);
            if (tagval != NULL && LLVMTypeOf(tagval) == LLVMStructGetTypeAtIndex(tollvm, totag->index)) {
                LLVMValueRef *elems = (LLVMValueRef *)memAllocBlk((nfields ? nfields : 1) * sizeof(LLVMValueRef));
                for (unsigned i = 0; i < nfields; ++i)
                    elems[i] = i == totag->index ? tagval : LLVMConstNull(LLVMStructGetTypeAtIndex(tollvm, i));
                return LLVMConstNamedStruct(tollvm, elems, nfields);
            }
        }
    }
    if (totype->tag == StructTag || totype->tag == ArrayTag) {
        // safe-trust.html: a reinterpretation re-casts a value "as if it were a
        // value of a different, but same-sized type". castTypeCheck enforces
        // that by comparing castBitsize, which has no answer for a struct --
        // it knows nothing of field layout, padding or alignment. So a struct
        // target is checked here instead, where the target's data layout gives
        // the real size. Without it the store/load below allocated the source's
        // bytes and loaded the target's, reading past the allocation whenever
        // the target was larger.
        // A guard now: castTypeCheck refuses (ErrorAsTarget) every 'as' onto a
        // struct or enum but a coercion, a variant as its enum, which is always
        // the same size, so no user path reaches the error below until 'trust'
        // allows other struct recasts, when this same-size check matters again.
        LLVMTypeRef fromllvm = genlType(gen, ((IExpNode*)exp)->vtype);
        LLVMTypeRef tollvm = genlType(gen, totype);
        unsigned long long fromsize = LLVMABISizeOfType(gen->datalayout, fromllvm);
        unsigned long long tosize = LLVMABISizeOfType(gen->datalayout, tollvm);
        if (fromsize != tosize) {
            errorMsgNode(exp, ErrorRecastSize,
                "May only reinterpret a value as a same-sized type: size %llu here, %llu in the target.",
                fromsize, tosize);
            return LLVMGetUndef(tollvm);
        }
        // LLVM does not bitcast structs or arrays, so this store/load hack gets around that problem
        LLVMValueRef tempspaceptr = genlAlloca(gen, fromllvm, "");
        // The slot is read as the other type, whose alignment may be larger than that of the
        // type stored in it: a variant widened to the enum it belongs to, an enum holding a
        // vector being aligned for it. The load's alignment is the target's, so the slot is
        // aligned for both
        unsigned fromalign = LLVMABIAlignmentOfType(gen->datalayout, fromllvm);
        unsigned toalign = LLVMABIAlignmentOfType(gen->datalayout, tollvm);
        LLVMSetAlignment(tempspaceptr, fromalign > toalign ? fromalign : toalign);
        LLVMValueRef store = LLVMBuildStore(gen->builder, genexp, tempspaceptr);
        LLVMValueRef castptr = LLVMBuildBitCast(gen->builder, tempspaceptr, LLVMPointerType(tollvm, 0), "");
        return LLVMBuildLoad2(gen->builder, tollvm, castptr, "");
    }
    // A bitcast reinterprets a value of one first-class type as another, but
    // LLVM will not use it to move between the pointer and integer kinds: it
    // spells pointer-to-integer 'ptrtoint' and the reverse 'inttoptr'. Pick by
    // the generated LLVM kinds rather than the Cone tags, since that is what
    // the instruction has to agree with -- a reference is not always a plain
    // pointer once virtual references and fat pointers are in play.
    LLVMTypeRef tollvm = genlType(gen, totype);
    LLVMTypeKind fromkind = LLVMGetTypeKind(LLVMTypeOf(genexp));
    LLVMTypeKind tokind = LLVMGetTypeKind(tollvm);
    if (fromkind == LLVMPointerTypeKind && tokind == LLVMIntegerTypeKind)
        return LLVMBuildPtrToInt(gen->builder, genexp, tollvm, "");
    if (fromkind == LLVMIntegerTypeKind && tokind == LLVMPointerTypeKind)
        return LLVMBuildIntToPtr(gen->builder, genexp, tollvm, "");
    // A raw pointer made a thin reference, a borrow or an owning reference alike
    // (any reference that is one pointer): a reference is never null, and a program
    // that makes one from a null pointer broke that. Said to the optimizer, so that
    // the test an 'Option[&T]' holds for its None (the null pointer) is folded
    // where the borrow is built (ListIter.next), and a loop over such a cursor
    // is not stopped at every step by a test that cannot fail. The cast is no
    // check: a null pointer cast here is undefined behaviour, and the null tests
    // around it may be deleted
    if (gen->fn != NULL && fromkind == LLVMPointerTypeKind && tokind == LLVMPointerTypeKind && totype->tag == RefTag) {
        INode *fromtype = itypeGetTypeDcl(((IExpNode*)exp)->vtype);
        if (fromtype->tag == PtrTag && !refIsFat((RefNode*)totype)) {
            LLVMValueRef nonnull = LLVMBuildICmp(gen->builder, LLVMIntNE, genexp, LLVMConstNull(LLVMTypeOf(genexp)), "nonnull");
            unsigned id = LLVMLookupIntrinsicID("llvm.assume", strlen("llvm.assume"));
            LLVMValueRef assumefn = LLVMGetIntrinsicDeclaration(gen->module, id, NULL, 0);
            LLVMBuildCall2(gen->builder, LLVMIntrinsicGetType(gen->context, id, NULL, 0), assumefn, &nonnull, 1, "");
        }
    }
    return LLVMBuildBitCast(gen->builder, genexp, tollvm, "");
}

// Generate not
LLVMValueRef genlNot(GenState *gen, LogicNode* node) {
    return LLVMBuildXor(gen->builder, genlExpr(gen, node->lexp), LLVMConstInt(LLVMInt1TypeInContext(gen->context), 1, 0), "not");
}

// Generate and, or
LLVMValueRef genlLogic(GenState *gen, LogicNode* node) {
    LLVMBasicBlockRef logicblks[2];
    LLVMValueRef logicvals[2];

    // Set up basic blocks
    LLVMBasicBlockRef logicphi = genlInsertBlock(gen, node->tag==AndLogicTag? "andphi" : "orphi");
    LLVMBasicBlockRef logicrhs = genlInsertBlock(gen, node->tag == AndLogicTag ? "andrhs" : "orrhs");

    // Generate left-hand condition and conditional branch
    logicvals[0] = genlExpr(gen, node->lexp);
    if (node->tag==OrLogicTag)
        LLVMBuildCondBr(gen->builder, logicvals[0], logicphi, logicrhs);
    else
        LLVMBuildCondBr(gen->builder, logicvals[0], logicrhs, logicphi);
    logicblks[0] = LLVMGetInsertBlock(gen->builder);

    // Generate right-hand condition and branch to phi. It runs on some paths
    // only, so a temporary it made dies at its end.
    LLVMPositionBuilderAtEnd(gen->builder, logicrhs);
    uint32_t tempmark = gen->tempcnt;
    logicvals[1] = genlExpr(gen, node->rexp);
    genlTempsEnd(gen, tempmark);
    LLVMBuildBr(gen->builder, logicphi);
    logicblks[1] = LLVMGetInsertBlock(gen->builder);

    // Generate phi
    LLVMPositionBuilderAtEnd(gen->builder, logicphi);
    LLVMValueRef phi = LLVMBuildPhi(gen->builder, genlType(gen, (INode*)boolType), "logicval");
    LLVMAddIncoming(phi, logicvals, logicblks, 2);
    return phi;
}

// Store 'count' elements of the array at 'dest' from 'start', each the value
// 'val': a constant generated once and stored by a loop, or by a memset when
// null; anything else generated in the loop, so evaluated once for each
// element. A run of one is a store. Where 'barriertype' is given, the array
// is in a traced region's memory, and each element stored, of that type, is
// handed to the write barrier (genlBarrierAt), as a store through a
// reference is: evaluating the next element may run the collector.
static void genlArrayRun(GenState *gen, LLVMTypeRef arraytype, LLVMValueRef dest,
                         uint64_t start, uint64_t count, INode *val, INode *barriertype) {
    if (count == 0)
        return;
    LLVMTypeRef usize = genlUsize(gen);
    LLVMTypeRef elemtype = LLVMGetElementType(arraytype);
    LLVMValueRef index[2] = { LLVMConstInt(usize, 0, 0), LLVMConstInt(usize, start, 0) };
    LLVMValueRef constval = litIsLiteral(val) ? genlExpr(gen, val) : NULL;
    if (count == 1) {
        LLVMValueRef elemval = constval ? constval : genlExpr(gen, val);
        LLVMValueRef elemptr = LLVMBuildInBoundsGEP2(gen->builder, arraytype, dest, index, 2, "elem");
        LLVMBuildStore(gen->builder, elemval, elemptr);
        if (barriertype)
            genlBarrierAt(gen, elemptr, barriertype);
        return;
    }
    if (constval && LLVMIsConstant(constval) && LLVMIsNull(constval)) {
        LLVMValueRef at = LLVMBuildInBoundsGEP2(gen->builder, arraytype, dest, index, 2, "fillat");
        LLVMBuildMemSet(gen->builder, at, LLVMConstInt(LLVMInt8TypeInContext(gen->context), 0, 0),
            LLVMConstInt(usize, count * LLVMABISizeOfType(gen->datalayout, elemtype), 0),
            LLVMABIAlignmentOfType(gen->datalayout, elemtype));
        return;
    }
    LLVMBasicBlockRef entryblk = LLVMGetInsertBlock(gen->builder);
    LLVMBasicBlockRef doneblk = genlInsertBlock(gen, "filldone");
    LLVMBasicBlockRef loopblk = genlInsertBlock(gen, "fillloop");
    LLVMBuildBr(gen->builder, loopblk);
    LLVMPositionBuilderAtEnd(gen->builder, loopblk);
    LLVMValueRef counter = LLVMBuildPhi(gen->builder, usize, "fillindex");
    // The value is made again for each element, so a temporary it made dies
    // each time round
    uint32_t tempmark = gen->tempcnt;
    LLVMValueRef elemval = constval ? constval : genlExpr(gen, val);
    index[1] = counter;
    LLVMValueRef elemptr = LLVMBuildInBoundsGEP2(gen->builder, arraytype, dest, index, 2, "fillelem");
    LLVMBuildStore(gen->builder, elemval, elemptr);
    if (barriertype)
        genlBarrierAt(gen, elemptr, barriertype);
    genlTempsEnd(gen, tempmark);
    LLVMValueRef next = LLVMBuildAdd(gen->builder, counter, LLVMConstInt(usize, 1, 0), "fillnext");
    LLVMValueRef more = LLVMBuildICmp(gen->builder, LLVMIntULT, next, LLVMConstInt(usize, start + count, 0), "fillmore");
    // Evaluating the value may have split the loop's block, so the back edge
    // leaves from wherever the builder is now
    LLVMBasicBlockRef loopend = LLVMGetInsertBlock(gen->builder);
    LLVMBuildCondBr(gen->builder, more, loopblk, doneblk);
    LLVMValueRef incoming[2] = { LLVMConstInt(usize, start, 0), next };
    LLVMBasicBlockRef fromblks[2] = { entryblk, loopend };
    LLVMAddIncoming(counter, incoming, fromblks, 2);
    LLVMPositionBuilderAtEnd(gen->builder, doneblk);
}

// Fill the array at 'dest' in place from the literal of its contents
// (contentsArrayLit), element by element: a value listed is stored into its
// element, a value repeated in a loop (the literal's repeats) and a fill
// form's one constant are each a run (genlArrayRun). Nothing is stored as one
// aggregate, which LLVM's instruction selection takes apart element by
// element, and at a hundred thousand of them crashes doing so.
//
// The scalars of an array written with several sizes (the literal's nsizes)
// are stored into it seen as one array of them, '[24 x i8]' for
// 'Array[u8, 2, 3, 4]', which is the same memory row-major. Where 'traced',
// the array is in a traced region's memory, and each store takes the write
// barrier (genlArrayRun).
void genlArrayLitInto(GenState *gen, ArrayNode *lit, LLVMValueRef dest, int traced) {
    INode *elemtype = arrayElemType(itypeGetTypeDcl(lit->vtype));
    LLVMTypeRef arraytype;
    if (lit->nsizes > 1) {
        uint64_t count = 1;
        INode *level = itypeGetTypeDcl(lit->vtype);
        for (uint32_t i = 0; i < lit->nsizes; ++i) {
            count *= arrayDim1(level);
            elemtype = arrayElemType(level);
            level = itypeGetTypeDcl(elemtype);
        }
        arraytype = LLVMArrayType2(genlType(gen, elemtype), count);
    }
    else
        arraytype = genlType(gen, lit->vtype);
    INode *barriertype = traced ? elemtype : NULL;
    if (lit->dimens->used > 0) {
        genlArrayRun(gen, arraytype, dest, 0, LLVMGetArrayLength2(arraytype), nodesGet(lit->elems, 0), barriertype);
        return;
    }
    uint64_t start = 0;
    for (uint32_t index = 0; index < lit->elems->used; ++index) {
        uint64_t count = lit->repeats ? lit->repeats[index] : 1;
        genlArrayRun(gen, arraytype, dest, start, count, nodesGet(lit->elems, index), barriertype);
        start += count;
    }
}

// Does a variable's initializer fill it in place (genlArrayLitInto): an
// array's contents repeating a value in a loop, or a fill form of more than
// ArrayRepeatUnroll elements, or the scalars of an array written with
// several sizes
static int genlArrayLitFillsInPlace(INode *value) {
    if (value->tag != ArrayLitTag)
        return 0;
    ArrayNode *lit = (ArrayNode *)value;
    return lit->repeats != NULL || lit->nsizes > 1
        || (lit->dimens->used > 0 && arrayDim1(itypeGetTypeDcl(lit->vtype)) > ArrayRepeatUnroll);
}

// The rows of a constant array of 'levels' levels of the array type
// 'arraytype', from its scalars at '*scalarp', row-major, each taken in turn
static LLVMValueRef genlArrayConstRows(GenState *gen, INode *arraytype, uint32_t levels, LLVMValueRef **scalarp) {
    INode *arraydcl = itypeGetTypeDcl(arraytype);
    uint64_t count = arrayDim1(arraydcl);
    INode *elemtype = arrayElemType(arraydcl);
    LLVMValueRef *parts = (LLVMValueRef *)memAllocBlk((count ? count : 1) * sizeof(LLVMValueRef));
    for (uint64_t i = 0; i < count; ++i)
        parts[i] = levels > 1 ? genlArrayConstRows(gen, elemtype, levels - 1, scalarp) : *(*scalarp)++;
    return LLVMConstArray2(genlType(gen, elemtype), parts, count);
}

// The value of the scalars of an array written with several sizes: a constant
// of the nested array type when every one is a constant, its rows built from
// the scalars in order; otherwise filled in memory as a variable is
// (genlArrayLitInto) and read from there
static LLVMValueRef genlArrayLitScalars(GenState *gen, ArrayNode *lit) {
    LLVMTypeRef arraytype = genlType(gen, lit->vtype);
    if (!arrayLitIsLiteral(lit)) {
        LLVMValueRef temp = genlAlloca(gen, arraytype, "arraylit");
        genlArrayLitInto(gen, lit, temp, 0);
        return LLVMBuildLoad2(gen->builder, arraytype, temp, "");
    }
    uint64_t size = 0;
    if (lit->dimens->used > 0)
        size = ((ULitNode *)nodesGet(lit->dimens, 0))->uintlit;
    else {
        for (uint32_t index = 0; index < lit->elems->used; ++index)
            size += lit->repeats ? lit->repeats[index] : 1;
    }
    LLVMValueRef *listed = (LLVMValueRef *)memAllocBlk(lit->elems->used * sizeof(LLVMValueRef));
    int allnull = 1;
    for (uint32_t index = 0; index < lit->elems->used; ++index) {
        listed[index] = genlExpr(gen, nodesGet(lit->elems, index));
        allnull = allnull && LLVMIsNull(listed[index]);
    }
    if (allnull)
        return LLVMConstNull(arraytype);
    LLVMValueRef *scalars = (LLVMValueRef *)memAllocBlk((size ? size : 1) * sizeof(LLVMValueRef));
    LLVMValueRef *scalarp = scalars;
    for (uint32_t index = 0; index < lit->elems->used; ++index) {
        uint64_t cnt = lit->dimens->used > 0 ? size : lit->repeats ? lit->repeats[index] : 1;
        while (cnt--)
            *scalarp++ = listed[index];
    }
    scalarp = scalars;
    return genlArrayConstRows(gen, lit->vtype, lit->nsizes, &scalarp);
}

// Generate local variable
LLVMValueRef genlLocalVar(GenState *gen, VarDclNode *var) {
    assert(var->tag == VarDclTag);
    LLVMValueRef val = NULL;
    // A static's storage is a global, named after the function that owns it and
    // initialized once, before anything runs. The declaration statement
    // itself does nothing at run time; every use loads or stores the global
    // through llvmvar exactly as it would an alloca.
    if (var->flags & FlagStatic) {
        if (var->llvmvar == NULL) {
            genlGloVarName(gen, var);
            // The initial value is a global's initializer: a constant built where no
            // function runs (gen->fn is NULL there, which genlRecast reads to re-type
            // a payload-less variant as its enum). Built inside the owning function it
            // went through a stack slot, and an instruction is no initializer.
            LLVMValueRef svfn = gen->fn;
            gen->fn = NULL;
            genlGloVar(gen, var);
            gen->fn = svfn;
        }
        return NULL;
    }
    // A match's binding by value is the matched value under its variant's name
    // (flow.c, flowMatchInPlace), so it names the matched value's own storage,
    // which the variant's layout reads as the conversion does: a copy would
    // take what a swap or store puts into the binding away from the variable
    // that finalizes it, and leave that variable's original to die twice
    if (flowMatchInPlace(var)) {
        VarDclNode *matchvar = (VarDclNode *)((NameUseNode *)flowMatchBound((INode *)var))->dclnode;
        assert(matchvar->llvmvar);
        var->llvmvar = matchvar->llvmvar;
        // The binding is one more name for that slot, which a debugger reads by its own
        genlDiVar(gen, var, var->llvmvar, 0);
        genlDropFlagBegin(gen, var, DropFlagWhole);
        return LLVMBuildLoad2(gen->builder, genlType(gen, var->vtype), var->llvmvar, "");
    }
    // A generator's local that lives across a seam is the generator's frame's,
    // found when its function began (genlGenBegin)
    if (!genlGenFrameVar(gen, var)) {
        var->llvmvar = genlAlloca(gen, genlType(gen, var->vtype), &var->namesym->namestr);
        genlRootNote(gen, var->llvmvar, var->vtype);
        genlDiVar(gen, var, var->llvmvar, 0);
    }
    // A construction by a declared 'init' fills the variable in place
    if (var->value && genlNewInto(gen, var->value, var->llvmvar))
        val = LLVMBuildLoad2(gen->builder, genlType(gen, var->vtype), var->llvmvar, "");
    // So do an array's contents with a value repeated many times
    else if (var->value && genlArrayLitFillsInPlace(var->value))
        genlArrayLitInto(gen, (ArrayNode *)var->value, var->llvmvar, 0);
    else if (var->value) {
        val = genlExprForLocal(gen, var->value);
        LLVMBuildStore(gen->builder, val, var->llvmvar);
    }
    genlDropFlagBegin(gen, var, var->value ? DropFlagWhole : DropFlagEmpty);
    return val;
}

static LLVMValueRef genlIsVariant(GenState *gen, CastNode *isnode, LLVMValueRef val, INode *exptype, int viaref,
                                  StructNode *structtype);
static FieldDclNode *genlTagField(StructNode *structtype);
static LLVMValueRef genlTagLoad(GenState *gen, LLVMValueRef val, INode *exptype, int viaref, FieldDclNode *tagnode);

// Returns a boolean indicating whether some value may be downcast to the specialized type
LLVMValueRef genlIsType(GenState *gen, CastNode *isnode) {
    LLVMValueRef val = genlExpr(gen, isnode->exp);
    INode *exptype = iexpGetTypeDcl(isnode->exp);
    INode *istype = itypeGetTypeDcl(isnode->typ);
    StructNode *structtype = (StructNode*)(istype->tag == RefTag ? itypeGetTypeDcl(((RefNode*)istype)->vtexp) : istype);

    // If pattern matching a virtual reference, compare vtable pointers.
    //
    // The vtable to look in is the one the reference's own type names, not the
    // one the concrete type inherits from. A type may satisfy a trait
    // structurally without naming it -- which mod-substitution.html#virtref treats as the
    // ordinary case -- so it has no base trait to ask, and where it does have
    // one, a reference to an intermediate trait carries that trait's vtable
    // rather than the bottom-most one. The coercion that built the reference
    // registered this concrete type's implementation in exactly this vtable.
    if (exptype->tag == VirtRefTag) {
        LLVMValueRef vtablep = LLVMBuildExtractValue(gen->builder, val, 1, "");
        StructNode *reftrait = (StructNode*)itypeGetTypeDcl(((RefNode*)exptype)->vtexp);
        Vtable *vtable = reftrait->vtable;
        genlVtable(gen, vtable);

        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(vtable->impl, cnt, nodesp)) {
            VtableImpl *impl = (VtableImpl*)*nodesp;
            if (impl->structdcl == (INode*)structtype) {
                // The distance between the two vtables, in vtables: the
                // pointer difference written out, as LLVM's own was
                LLVMTypeRef i64 = LLVMInt64TypeInContext(gen->context);
                LLVMValueRef lhs = LLVMBuildPtrToInt(gen->builder, vtablep, i64, "");
                LLVMValueRef rhs = LLVMBuildPtrToInt(gen->builder, impl->llvmvtablep, i64, "");
                LLVMValueRef diff = LLVMBuildSub(gen->builder, lhs, rhs, "");
                diff = LLVMBuildExactSDiv(gen->builder, diff, LLVMSizeOf(vtable->llvmvtable), "");
                LLVMValueRef zero = LLVMConstInt(i64, 0, 0);
                return LLVMBuildICmp(gen->builder, LLVMIntEQ, diff, zero, "isvtable");
            }
        }
        // The coercion that built the virtual reference is what registers a
        // concrete type in the trait's vtable, and a narrowing arm naming a
        // type registers it too
        errorUnreachable((INode*)isnode, "a narrowing whose concrete type has no entry in the reference's vtable");
        return NULL;
    }

    // A trait pattern tests the tag against each variant that complies [topic 7]
    if (isnode->variants) {
        LLVMValueRef any = NULL;
        INode **variantp;
        uint32_t variantcnt;
        for (nodesFor(isnode->variants, variantcnt, variantp)) {
            LLVMValueRef test = genlIsVariant(gen, isnode, val, exptype, exptype->tag == RefTag, (StructNode*)*variantp);
            any = any ? LLVMBuildOr(gen->builder, any, test, "istrait") : test;
        }
        return any;
    }
    return genlIsVariant(gen, isnode, val, exptype, istype->tag == RefTag, structtype);
}

// Does the tagged (or nullable-pointer) value 'val', through a reference if 'viaref', hold this variant?
static LLVMValueRef genlIsVariant(GenState *gen, CastNode *isnode, LLVMValueRef val, INode *exptype, int viaref,
                                  StructNode *structtype) {
    // Special handling for nullable pointers
    if (structtype->flags & NullablePtr) {
        LLVMTypeRef ptrtype = structtype->llvmtype;
        // Matching through a reference hands over the address of the value, so
        // load it before testing it against null -- the tagged path below reads
        // its tag field through the same kind of reference for the same reason.
        if (viaref)
            val = LLVMBuildLoad2(gen->builder, genlPointeeType(gen, exptype), val, "nullable");
        // A virtual reference or a slice is two words, and the empty variant is
        // the one whose first word, the pointer, is null -- as the variant
        // literal builds it -- so that word is what is compared, against a null
        // of its own type
        if (LLVMGetTypeKind(ptrtype) != LLVMPointerTypeKind) {
            val = LLVMBuildExtractValue(gen->builder, val, 0, "ptr");
            ptrtype = LLVMStructGetTypeAtIndex(ptrtype, 0);
        }
        LLVMValueRef nullptr = LLVMConstPointerNull(ptrtype);
        LLVMIntPredicate cmpop = structtype->fields.used == 1 ? LLVMIntEQ : LLVMIntNE;
        return LLVMBuildICmp(gen->builder, cmpop, val, nullptr, "isnull");
    }

    // Pattern match whether termnode's tag matches desired concrete struct type
    // Find and extract tag field from val, then compare with to-type's tag number
    FieldDclNode *tagnode = genlTagField(structtype);
    if (tagnode) {
        val = genlTagLoad(gen, val, exptype, viaref, tagnode);
        LLVMValueRef tagval = genlTagConst(genlType(gen, tagnode->vtype), structtype);
        return LLVMBuildICmp(gen->builder, LLVMIntEQ, val, tagval, "istag");
    }
    // castIsTypeCheck refuses a downcast whose source struct has no tag field,
    // and the target is a subtype of that source, so it carries the tag too
    errorUnreachable((INode*)isnode, "a narrowing to a type carrying no tag field");
    return NULL;
}

// The tag field of an enum's variant, or NULL for a struct that has none
static FieldDclNode *genlTagField(StructNode *structtype) {
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&structtype->fields, cnt, nodesp)) {
        if ((*nodesp)->flags & IsTagField)
            return (FieldDclNode*)*nodesp;
    }
    return NULL;
}

// The tag of the tagged value 'val', through a reference if 'viaref'
static LLVMValueRef genlTagLoad(GenState *gen, LLVMValueRef val, INode *exptype, int viaref, FieldDclNode *tagnode) {
    if (viaref) {
        val = LLVMBuildStructGEP2(gen->builder, genlPointeeType(gen, exptype), val, tagnode->index, "tagref");
        return LLVMBuildLoad2(gen->builder, genlType(gen, tagnode->vtype), val, "tag");
    }
    return LLVMBuildExtractValue(gen->builder, val, tagnode->index, "tag");
}

// ---- A match as an LLVM 'switch' [match: jump tables] ----
//
// A match is de-sugared at parse time into an 'if' chain (FlagIfMatch), so that flow,
// borrows, narrowing and exhaustiveness work on 'if' nodes unchanged. Here its leading
// arms whose tests are all constants, ranges or variants of the one matched value become
// a single 'switch' of that value; the arms' blocks are generated as the chain's are
// (a binding is code in the block, not part of the test), and the rest of the chain,
// from the first arm that tests anything else (a guard, a comparison, a call, a
// 'match a, b' row) or is the 'else', is the switch's default.
//
// A range is spelled out as one case for each value it holds, up to SwitchMaxRange, and
// an arm with a larger one, or that would take the switch past SwitchMaxLabels cases, is
// the first arm of the chain. A value an earlier arm took keeps that arm. A match on a
// nullable-pointer enum, a virtual reference or a float stays a chain.
#define SwitchMaxLabels 512
#define SwitchMaxRange 128
#define SwitchMinArms 2

typedef struct {
    int started;            // the first test has set the kind of value
    int tagged;             // the value is an enum's tag, else an integer or character
    INode *subject;         // the matched expression, as the first test reads it
    INode *typedcl;         // integer: the matched value's type
    LLVMTypeRef valtype;    // the LLVM type switched on
    INode *exptype;         // tagged: the matched expression's type
    int viaref;             // tagged: the value is a reference to the enum
    FieldDclNode *tagnode;  // tagged: the field the tag sits in
    uint32_t nlabels;
    uint64_t label[SwitchMaxLabels];
    uint32_t arm[SwitchMaxLabels];
} SwitchPlan;

// Give a label to an arm, unless an earlier arm has it. Zero if the switch is full.
static int genlSwitchLabel(SwitchPlan *plan, uint64_t label, uint32_t arm) {
    for (uint32_t k = 0; k < plan->nlabels; ++k)
        if (plan->label[k] == label)
            return 1;
    if (plan->nlabels == SwitchMaxLabels)
        return 0;
    plan->label[plan->nlabels] = label;
    plan->arm[plan->nlabels++] = arm;
    return 1;
}

// A call of a number's built-in comparison with the matched value first: the
// intrinsic it is, and the two operands
static int genlSwitchCompare(INode *cond, int16_t *op, INode **matched, INode **value) {
    if (cond->tag != FnCallTag)
        return 0;
    FnCallNode *call = (FnCallNode*)cond;
    if (!(call->flags & FlagOperator) || call->methfld != NULL || call->objfn == NULL || !isNameUseNode(call->objfn)
        || call->args == NULL || call->args->used != 2)
        return 0;
    INode *callee = ((NameUseNode*)call->objfn)->dclnode;
    if (callee == NULL || callee->tag != FnDclTag || ((FnDclNode*)callee)->value == NULL
        || ((FnDclNode*)callee)->value->tag != IntrinsicTag || intrinsicIsDeclared((FnDclNode*)callee))
        return 0;
    *op = ((IntrinsicNode*)((FnDclNode*)callee)->value)->intrinsicFn;
    *matched = nodesGet(call->args, 0);
    *value = nodesGet(call->args, 1);
    return 1;
}

// The matched value of an integer test, which must be the one the plan has, and
// whose type sets the plan's if it is the first
static int genlSwitchInt(GenState *gen, SwitchPlan *plan, INode *matched) {
    if (!isExpNode(matched))
        return 0;
    INode *typedcl = iexpGetTypeDcl(matched);
    if ((typedcl->tag != IntNbrTag && typedcl->tag != UintNbrTag) || ((NbrNode*)typedcl)->bits < 2)
        return 0;
    if (!plan->started) {
        plan->started = 1;
        plan->tagged = 0;
        plan->subject = matched;
        plan->typedcl = typedcl;
        plan->valtype = genlType(gen, typedcl);
        return 1;
    }
    return !plan->tagged && plan->typedcl == typedcl;
}

// The constant a test compares with: a literal of the matched value's type, or a
// named constant that is one. Its bits at the width of that type.
static int genlSwitchConst(GenState *gen, SwitchPlan *plan, INode *node, uint64_t *bits) {
    while (isNameUseNode(node) && ((NameUseNode*)node)->dclnode && ((NameUseNode*)node)->dclnode->tag == ConstDclTag)
        node = ((ConstDclNode*)((NameUseNode*)node)->dclnode)->value;
    if (node == NULL || node->tag != ULitTag || (node->flags & (FlagMatchAny | FlagUnkType)))
        return 0;
    if (iexpGetTypeDcl(node) != plan->typedcl)
        return 0;
    unsigned width = LLVMGetIntTypeWidth(plan->valtype);
    uint64_t val = ((ULitNode*)node)->uintlit;
    *bits = width < 64 ? val & ((1ull << width) - 1) : val;
    return 1;
}

// The bits of a constant as the number it is, widened to 64 bits as its type's sign says
static int64_t genlSwitchSigned(SwitchPlan *plan, uint64_t bits) {
    unsigned width = LLVMGetIntTypeWidth(plan->valtype);
    return width < 64 ? (int64_t)(bits << (64 - width)) >> (64 - width) : (int64_t)bits;
}

// A range pattern, 'v >= lo and v <= hi' or 'v >= lo and v < hi': one label for
// each value it holds
static int genlSwitchRange(GenState *gen, SwitchPlan *plan, LogicNode *range, uint32_t arm) {
    int16_t loop, hiop;
    INode *lomatched, *lo, *himatched, *hi;
    if (!genlSwitchCompare(range->lexp, &loop, &lomatched, &lo) || !genlSwitchCompare(range->rexp, &hiop, &himatched, &hi))
        return 0;
    int issigned = loop == SGeIntrinsic;
    int exclusive = hiop == (issigned ? SLtIntrinsic : LtIntrinsic);
    if ((loop != GeIntrinsic && loop != SGeIntrinsic) || (hiop != (issigned ? SLeIntrinsic : LeIntrinsic) && !exclusive))
        return 0;
    uint64_t lobits, hibits;
    if (!genlSwitchInt(gen, plan, lomatched) || !genlSwitchInt(gen, plan, himatched)
        || !genlSwitchConst(gen, plan, lo, &lobits) || !genlSwitchConst(gen, plan, hi, &hibits))
        return 0;
    unsigned width = LLVMGetIntTypeWidth(plan->valtype);
    uint64_t mask = width < 64 ? (1ull << width) - 1 : ~0ull;
    uint64_t first, count;
    if (issigned) {
        int64_t slo = genlSwitchSigned(plan, lobits), shi = genlSwitchSigned(plan, hibits);
        if (exclusive ? shi <= slo : shi < slo)
            return 1;       // no value is in it
        first = (uint64_t)slo;
        count = (uint64_t)shi - (uint64_t)slo + (exclusive ? 0 : 1);
    }
    else {
        if (exclusive ? hibits <= lobits : hibits < lobits)
            return 1;
        first = lobits;
        count = hibits - lobits + (exclusive ? 0 : 1);
    }
    if (count == 0 || count > SwitchMaxRange)
        return 0;
    for (uint64_t k = 0; k < count; ++k)
        if (!genlSwitchLabel(plan, (first + k) & mask, arm))
            return 0;
    return 1;
}

// The variants an 'is' test names, as labels. A test of any other kind of value, or
// of a variant held as a null pointer, is no label.
static int genlSwitchIs(GenState *gen, SwitchPlan *plan, CastNode *isnode, uint32_t arm) {
    if ((isnode->flags & FlagMatchValue) || castPatternPending(isnode->typ) || !isTypeNode(isnode->typ) || !isExpNode(isnode->exp))
        return 0;
    INode *exptype = iexpGetTypeDcl(isnode->exp);
    INode *istype = itypeGetTypeDcl(isnode->typ);
    if (exptype->tag == VirtRefTag || exptype->tag == UnknownTag)
        return 0;
    int viaref = isnode->variants ? exptype->tag == RefTag : istype->tag == RefTag;
    StructNode *single = NULL;
    if (!isnode->variants) {
        INode *target = istype->tag == RefTag ? itypeGetTypeDcl(((RefNode*)istype)->vtexp) : istype;
        if (target->tag != StructTag)
            return 0;
        single = (StructNode*)target;
    }
    Nodes *variants = isnode->variants;
    uint32_t nvariants = variants ? variants->used : 1;
    for (uint32_t k = 0; k < nvariants; ++k) {
        StructNode *variant = single ? single : (StructNode*)nodesGet(variants, k);
        if (variant->tag != StructTag || (variant->flags & NullablePtr))
            return 0;
        FieldDclNode *tagnode = genlTagField(variant);
        if (tagnode == NULL)
            return 0;
        LLVMTypeRef tagtype = genlType(gen, tagnode->vtype);
        if (!plan->started) {
            plan->started = 1;
            plan->tagged = 1;
            plan->subject = isnode->exp;
            plan->exptype = exptype;
            plan->viaref = viaref;
            plan->tagnode = tagnode;
            plan->valtype = tagtype;
        }
        else if (!plan->tagged || plan->exptype != exptype || plan->viaref != viaref
            || plan->tagnode->index != tagnode->index || plan->valtype != tagtype)
            return 0;
        if (!genlSwitchLabel(plan, LLVMConstIntGetZExtValue(genlTagConst(tagtype, variant)), arm))
            return 0;
    }
    return 1;
}

// Can this arm's test be labels of the switch? Each alternative of a '|' must be.
static int genlSwitchTest(GenState *gen, SwitchPlan *plan, INode *cond, uint32_t arm) {
    switch (cond->tag) {
    case OrLogicTag:
        return genlSwitchTest(gen, plan, ((LogicNode*)cond)->lexp, arm) && genlSwitchTest(gen, plan, ((LogicNode*)cond)->rexp, arm);
    case AndLogicTag:
        // a row of 'match a, b' or a guard is a condition to test, no range
        if (cond->flags & (FlagMatchRow | FlagMatchGuard))
            return 0;
        return genlSwitchRange(gen, plan, (LogicNode*)cond, arm);
    case IsTag:
        return genlSwitchIs(gen, plan, (CastNode*)cond, arm);
    case FnCallTag:
    {
        int16_t op;
        INode *matched, *value;
        uint64_t bits;
        if (!genlSwitchCompare(cond, &op, &matched, &value) || op != EqIntrinsic)
            return 0;
        if (!genlSwitchInt(gen, plan, matched) || !genlSwitchConst(gen, plan, value, &bits))
            return 0;
        return genlSwitchLabel(plan, bits, arm);
    }
    default:
        return 0;
    }
}

// Generate the leading arms of a match as a 'switch'. Answers how many arms it took, or
// 0 with nothing generated; the builder is left in the switch's default, where the
// chain carries on with the arms that follow.
static uint32_t genlIfSwitch(GenState *gen, IfNode *ifnode, LLVMBasicBlockRef endif, int hasval, LLVMValueRef mergeslot,
                             LLVMValueRef *blkvals, LLVMBasicBlockRef *blks, int *phicnt) {
    uint32_t count = ifnode->condblk->used / 2;
    SwitchPlan planbuf;
    SwitchPlan *plan = &planbuf;
    memset(plan, 0, sizeof(SwitchPlan));
    uint32_t narms = 0;
    while (narms < count) {
        INode *cond = nodesGet(ifnode->condblk, 2 * narms);
        uint32_t mark = plan->nlabels;
        if (cond == elseCond || !genlSwitchTest(gen, plan, cond, narms)) {
            plan->nlabels = mark;
            break;
        }
        ++narms;
    }
    if (narms < SwitchMinArms)
        return 0;

    // The matched value, read once: every test of the arms would have read the same
    // place before any arm ran
    uint32_t tempmark = gen->tempcnt;
    LLVMValueRef val = genlExpr(gen, plan->subject);
    if (plan->tagged)
        val = genlTagLoad(gen, val, plan->exptype, plan->viaref, plan->tagnode);
    genlTempsEnd(gen, tempmark);

    // One block for each arm, then the default: the rest of the chain, or the end
    LLVMBasicBlockRef *armblks = memAllocBlk(narms * sizeof(LLVMBasicBlockRef));
    for (uint32_t a = 0; a < narms; ++a)
        armblks[a] = LLVMInsertBasicBlockInContext(gen->context, endif, "ifblk");
    LLVMBasicBlockRef deflt = narms < count ? LLVMInsertBasicBlockInContext(gen->context, endif, "ifnext") : endif;
    LLVMValueRef sw = LLVMBuildSwitch(gen->builder, val, deflt, plan->nlabels);
    for (uint32_t k = 0; k < plan->nlabels; ++k)
        LLVMAddCase(sw, LLVMConstInt(plan->valtype, plan->label[k], 0), armblks[plan->arm[k]]);

    for (uint32_t a = 0; a < narms; ++a) {
        LLVMPositionBuilderAtEnd(gen->builder, armblks[a]);
        genlIfArm(gen, (BlockNode*)nodesGet(ifnode->condblk, 2 * a + 1), endif, hasval, mergeslot, blkvals, blks, phicnt);
    }
    LLVMPositionBuilderAtEnd(gen->builder, deflt);
    return narms;
}


// Add an attribute that takes no value ('noreturn', 'cold') to a function
void genlFnAttr(GenState *gen, LLVMValueRef fn, char *name) {
    unsigned kind = LLVMGetEnumAttributeKindForName(name, strlen(name));
    LLVMAddAttributeAtIndex(fn, LLVMAttributeFunctionIndex, LLVMCreateEnumAttribute(gen->context, kind, 0));
}

// The source file a node was written in, as a panic reports it: the file's
// name without its folders, so that a program says the same wherever it was
// built and carries no build path (Swift's '#fileID' lesson)
char *genlSrcFileName(INode *node, size_t *len) {
    char *url = node->lexer ? node->lexer->url : "";
    char *name = url;
    for (char *p = url; *p; ++p) {
        if (*p == '/' || *p == '\\')
            name = p + 1;
    }
    *len = strlen(name);
    return name;
}

// The address of a constant copy of a source file's name: a private constant
// global, made once per name in a module. The names already made are few (one
// per file whose code this object holds), so a short list remembers them;
// one found nowhere in it is made again, which costs bytes, not correctness.
// Its address is the flat one, as every global's is (genlFlatAddr).
//
// On a GPU target the list is also the module's list of source files: a
// file's id is its place among this module's, from 1, and a kernel's failed
// check records the id (genlgpu.c), its module listing each.
#define GenlSrcFileMax 256
static struct {
    LLVMModuleRef module;
    char *text;
    LLVMValueRef global;
} genlSrcFiles[GenlSrcFileMax];
static int genlSrcFileCnt = 0;

static LLVMValueRef genlSrcFileGlobal(GenState *gen, char *text, size_t len);
LLVMValueRef genlSrcFileText(GenState *gen, char *text, size_t len) {
    return genlFlatAddr(gen, genlSrcFileGlobal(gen, text, len));
}

int genlSrcFileId(GenState *gen, LLVMValueRef global) {
    int id = 0;
    for (int i = 0; i < genlSrcFileCnt; ++i) {
        if (genlSrcFiles[i].module != gen->module)
            continue;
        ++id;
        if (genlSrcFiles[i].global == global)
            return id;
    }
    return 0;
}

int genlSrcFileCount(GenState *gen) {
    int n = 0;
    for (int i = 0; i < genlSrcFileCnt; ++i)
        n += genlSrcFiles[i].module == gen->module;
    return n;
}

char *genlSrcFileAt(GenState *gen, int id) {
    for (int i = 0; i < genlSrcFileCnt; ++i) {
        if (genlSrcFiles[i].module == gen->module && --id == 0)
            return genlSrcFiles[i].text;
    }
    return "";
}

static LLVMValueRef genlSrcFileGlobal(GenState *gen, char *text, size_t len) {
    for (int i = 0; i < genlSrcFileCnt; ++i) {
        if (genlSrcFiles[i].module == gen->module && genlSrcFiles[i].text == text)
            return genlSrcFiles[i].global;
    }
    LLVMValueRef strconst = LLVMConstStringInContext2(gen->context, text, len, 0);
    LLVMValueRef sglobal = LLVMAddGlobal(gen->module, LLVMTypeOf(strconst), "srcfile");
    LLVMSetLinkage(sglobal, LLVMPrivateLinkage);
    LLVMSetGlobalConstant(sglobal, 1);
    LLVMSetUnnamedAddress(sglobal, LLVMGlobalUnnamedAddr);
    LLVMSetInitializer(sglobal, strconst);
    if (genlSrcFileCnt < GenlSrcFileMax) {
        genlSrcFiles[genlSrcFileCnt].module = gen->module;
        genlSrcFiles[genlSrcFileCnt].text = text;
        genlSrcFiles[genlSrcFileCnt++].global = sglobal;
    }
    return sglobal;
}

// A constant '&Array[u8]' slice of a source file's name
LLVMValueRef genlSrcFileSlice(GenState *gen, char *text, size_t len) {
    LLVMValueRef parts[2] = {genlSrcFileText(gen, text, len), LLVMConstInt(genlUsize(gen), len, 0)};
    return LLVMConstStructInContext(gen->context, parts, 2, 0);
}

// The runtime's entry for each failure the compiler checks for
// (packages/conestd/panic.cone), and how many values it reports before the
// location
static char *genlPanicEntry[] = {"cone_panicIndex", "cone_panicSlice", "cone_panicAlloc", "cone_panicDivide", "cone_panicInitAgain"};
static unsigned genlPanicValCnt[] = {2, 3, 1, 1, 0};

// End the program where a check the compiler inserted has failed: a call to
// the runtime's entry for the failure, handed the values it reports (each a
// usize) and the source location of 'site', then 'unreachable'. The entry is
// declared 'noreturn' and 'cold', so the check costs the hot path a compare
// and a branch LLVM expects never to take, and the call is placed out of line.
// WebAssembly links no conestd, and traps. Nor has a GPU: there the check
// calls what a kernel turns into a record of it in its error buffer, and its
// return (genlgpu.c), reporting the index or the range's end.
void genlPanic(GenState *gen, INode *site, GenlPanicKind kind, LLVMValueRef *vals) {
    if (gen->opt->gpu) {
        genlGpuFailCheck(gen, site, kind, kind == PanicIndex ? vals[0] : kind == PanicSlice ? vals[1] : NULL);
        LLVMBuildUnreachable(gen->builder);
        return;
    }
    if (gen->opt->wasm) {
        LLVMValueRef trap = LLVMGetNamedFunction(gen->module, "llvm.trap");
        if (!trap)
            trap = LLVMAddFunction(gen->module, "llvm.trap",
                LLVMFunctionType(LLVMVoidTypeInContext(gen->context), NULL, 0, 0));
        LLVMBuildCall2(gen->builder, LLVMGlobalGetValueType(trap), trap, NULL, 0, "");
        LLVMBuildUnreachable(gen->builder);
        return;
    }

    unsigned nvals = genlPanicValCnt[kind];
    LLVMTypeRef usize = genlUsize(gen);
    LLVMTypeRef parmtypes[6];
    for (unsigned i = 0; i < nvals; ++i)
        parmtypes[i] = usize;
    parmtypes[nvals] = LLVMPointerTypeInContext(gen->context, 0);
    parmtypes[nvals + 1] = usize;
    parmtypes[nvals + 2] = LLVMInt32TypeInContext(gen->context);
    LLVMTypeRef fntype = LLVMFunctionType(LLVMVoidTypeInContext(gen->context), parmtypes, nvals + 3, 0);
    LLVMValueRef fn = LLVMGetNamedFunction(gen->module, genlPanicEntry[kind]);
    if (!fn) {
        fn = LLVMAddFunction(gen->module, genlPanicEntry[kind], fntype);
        genlFnAttr(gen, fn, "noreturn");
        genlFnAttr(gen, fn, "cold");
        genlFnAttr(gen, fn, "nounwind");
    }

    LLVMValueRef args[6];
    for (unsigned i = 0; i < nvals; ++i)
        args[i] = vals[i];
    size_t filelen;
    char *file = genlSrcFileName(site, &filelen);
    args[nvals] = genlSrcFileText(gen, file, filelen);
    args[nvals + 1] = LLVMConstInt(usize, filelen, 0);
    args[nvals + 2] = LLVMConstInt(LLVMInt32TypeInContext(gen->context), site->linenbr, 0);
    LLVMBuildCall2(gen->builder, fntype, fn, args, nvals + 3, "");
    LLVMBuildUnreachable(gen->builder);
}

// Panic unless index < count, reporting both at 'site'
void genlBoundsCheck(GenState *gen, INode *site, LLVMValueRef index, LLVMValueRef count) {
    LLVMBasicBlockRef panicblk = genlInsertBlock(gen, "panic");
    LLVMBasicBlockRef boundsblk = genlInsertBlock(gen, "boundsok");
    LLVMValueRef compare = LLVMBuildICmp(gen->builder, LLVMIntULT, index, count, "");
    LLVMBuildCondBr(gen->builder, compare, boundsblk, panicblk);
    LLVMPositionBuilderAtEnd(gen->builder, panicblk);
    LLVMValueRef vals[2] = {index, count};
    genlPanic(gen, site, PanicIndex, vals);
    LLVMPositionBuilderAtEnd(gen->builder, boundsblk);
}

// A slice of part of an array or a slice, '&x[a..<b]': the address of element
// a and the count b - a ('a..=b' counts b too), once a <= b <= the count it is
// taken from is checked at run time, as an index is. The receiver is what the
// borrow was of: an array (reached directly or through a reference, whose
// dereference genlAddr reads through), or a slice's dereference. In a nested
// chain, '&v[i][a..<b]' or '&v[a..<b][c..<d]', it is the inner link instead, a
// reference to an array or a slice.
static LLVMValueRef genlSubslice(GenState *gen, FnCallNode *fncall) {
    INode *obj = fncall->objfn;
    INode *objtype = iexpGetTypeDcl(obj);
    LLVMValueRef base, count;
    LLVMTypeRef elemtype;   // What 'base' points at
    INode *arraydcl = objtype->tag == RefTag ? itypeGetTypeDcl(((RefNode*)objtype)->vtexp) : objtype;
    if (arraydcl->tag == ArrayTag) {
        ULitNode *dimen = (ULitNode*)nodesGet(((ArrayNode*)arraydcl)->dimens, 0);
        assert(dimen->tag == ULitTag);
        count = LLVMConstInt(genlUsize(gen), dimen->uintlit, 0);
        LLVMValueRef zeros[2] = {LLVMConstInt(genlUsize(gen), 0, 0), LLVMConstInt(genlUsize(gen), 0, 0)};
        // An array is memory, whose address is taken; a reference holds it
        LLVMTypeRef arraytype = genlType(gen, objtype->tag == RefTag ? arraydcl : genlAddrType(obj));
        LLVMValueRef arrayp = objtype->tag == RefTag ? genlExpr(gen, obj) : genlAddr(gen, obj);
        base = LLVMBuildGEP2(gen->builder, arraytype, arrayp, zeros, 2, "");
        elemtype = LLVMGetElementType(arraytype);   // an array's element, not a pointer's
    }
    else if (objtype->tag == ArrayRefTag) {
        LLVMValueRef arrref = genlExpr(gen, obj);
        count = LLVMBuildExtractValue(gen->builder, arrref, 1, "count");
        base = LLVMBuildExtractValue(gen->builder, arrref, 0, "sliceptr");
        elemtype = genlPointeeType(gen, objtype);
    }
    else {
        // fnCallArrIndex accepts a range only on an array or a slice, and a
        // borrow reaches a slice through the dereference borrowTypeCheck injected
        assert(objtype->tag == ArrayDerefTag && obj->tag == DerefTag);
        LLVMValueRef arrref = genlExpr(gen, ((StarNode *)obj)->vtexp);
        count = LLVMBuildExtractValue(gen->builder, arrref, 1, "count");
        base = LLVMBuildExtractValue(gen->builder, arrref, 0, "sliceptr");
        elemtype = genlPointeeType(gen, objtype);
    }
    // The bounds were made first where one holds a seam (genlPlacePre)
    LLVMValueRef *pre = gen->seams ? genlPreOf(gen, (INode *)fncall) : NULL;
    LLVMValueRef start = pre ? pre[0] : genlExpr(gen, nodesGet(fncall->args, 0));
    LLVMValueRef end = fncall->args->used > 1 ? (pre ? pre[1] : genlExpr(gen, nodesGet(fncall->args, 1))) : count;
    if (fncall->flags & FlagRangeIncl)
        end = LLVMBuildAdd(gen->builder, end, LLVMConstInt(genlUsize(gen), 1, 0), "rangeend");

    // Panic unless start <= end <= count
    LLVMBasicBlockRef panicblk = genlInsertBlock(gen, "panic");
    LLVMBasicBlockRef boundsblk = genlInsertBlock(gen, "rangeok");
    LLVMValueRef ordered = LLVMBuildICmp(gen->builder, LLVMIntULE, start, end, "");
    LLVMValueRef within = LLVMBuildICmp(gen->builder, LLVMIntULE, end, count, "");
    LLVMBuildCondBr(gen->builder, LLVMBuildAnd(gen->builder, ordered, within, ""), boundsblk, panicblk);
    LLVMPositionBuilderAtEnd(gen->builder, panicblk);
    LLVMValueRef vals[3] = {start, end, count};
    genlPanic(gen, (INode*)fncall, PanicSlice, vals);
    LLVMPositionBuilderAtEnd(gen->builder, boundsblk);

    LLVMValueRef slice = LLVMGetUndef(genlType(gen, fncall->vtype));
    LLVMValueRef first = LLVMBuildGEP2(gen->builder, elemtype, base, &start, 1, "");
    genlGpuSite(gen, first, (INode*)fncall);
    slice = LLVMBuildInsertValue(gen->builder, slice, first, 0, "sliceptr");
    return LLVMBuildInsertValue(gen->builder, slice,
        LLVMBuildSub(gen->builder, end, start, "slicelen"), 1, "slice");
}

// Index a fixed-size array, given a pointer to the array itself. The caller
// supplies that pointer because where it comes from depends on what is being
// indexed: an array lval has its address taken, while a reference to an array
// already holds the address as its value. 'pre' holds the indexes, where they
// were made before the array was reached (genlAddr), or is NULL.
static LLVMValueRef genlArrayIndex(GenState *gen, FnCallNode *fncall, ArrayNode *objtype, LLVMValueRef arrayp, LLVMValueRef *pre) {
    // Allocate a indexing buffer for GEP
    LLVMValueRef indexes[2];
    LLVMValueRef *indexp = &indexes[0];
    uint16_t nindex = objtype->dimens->used;
    if (nindex > 1)
        indexp = memAllocBlk(nindex * sizeof(LLVMValueRef));
    indexp[0] = LLVMConstInt(genlUsize(gen), 0, 0);
    
    // Populate indexing buffer
    for (int arg = 0; arg < nindex; arg++) {
        ULitNode *dimen = (ULitNode*)nodesGet(objtype->dimens, arg);
        assert(dimen->tag == ULitTag);
        LLVMValueRef count = LLVMConstInt(genlUsize(gen), dimen->uintlit, 0);
        LLVMValueRef index = pre ? pre[arg] : genlExpr(gen, nodesGet(fncall->args, arg));
        genlBoundsCheck(gen, (INode*)fncall, index, count);
        indexp[arg+1] = index;
    }
    return LLVMBuildGEP2(gen->builder, genlType(gen, (INode*)objtype), arrayp, indexp, nindex+1, "");
}

// Answer whether a field access reaches into a variant carrying the
// nullable-pointer optimization, which has no struct to index into: the
// variant's single nameable field is the whole value, at offset zero.
static int genlIsNullablePtrField(FnCallNode *fncall) {
    INode *objtyp = iexpGetTypeDcl(fncall->objfn);
    return objtyp->tag == StructTag && (objtyp->flags & NullablePtr) != 0;
}

// A member of a 'unionc', a C-style union: it is at the union's own address
static int genlIsUnioncField(FnCallNode *fncall) {
    INode *objtyp = iexpGetTypeDcl(fncall->objfn);
    if (objtyp->tag == RefTag)
        objtyp = itypeGetTypeDcl(((RefNode*)objtyp)->vtexp);
    return objtyp->tag == StructTag && ((StructNode*)objtyp)->isunionc;
}

// Generate an lval-ish pointer to the value (vs. load)
static LLVMValueRef genlAddrIn(GenState *gen, INode *lval);

LLVMValueRef genlAddr(GenState *gen, INode *lval) {
    // A place indexed through a seam: its indexes are made first, across the
    // seams, and the place is reached after them (genlPlacePre)
    if (genlNeedsPre(gen, lval)) {
        Nodes *places = newNodes(1);
        nodesAdd(&places, lval);
        uint32_t mark = genlPlacePre(gen, places);
        LLVMValueRef addr = genlAddrIn(gen, lval);
        genlPlacePreEnd(gen, mark);
        return addr;
    }
    return genlAddrIn(gen, lval);
}

static LLVMValueRef genlAddrIn(GenState *gen, INode *lval) {
    // A name may refer to a variable's storage or to a generated function.
    // There is no FnDclTag case below. A name bound to a function is a name use
    // of the FnDclNode (nameUseNameRes), and an anonymous function is lifted to
    // module scope and reached the same way, so no bare FnDclNode arrives here.
    // The one that used to be here called genlFn, which is not idempotent and
    // would have appended a second entry block to an already-generated function.
    // An inline function has no llvmvar, and never arrives: borrowTypeCheck
    // refuses a borrow of one (ErrorInlineRef).
    if (isNameUseNode(lval) && isExpNode(lval)) {
        INode *dclnode = ((NameUseNode *)lval)->dclnode;
        if (dclnode->tag == FnDclTag)
            return genlFnSym(gen, (FnDclNode*)dclnode);
        // A named constant has no storage of its own: each use is its literal
        // value (mod-globals.html#const, "Named constants"), so its address is the one
        // that literal gets. A constant array or string literal is placed in a
        // constant global; a struct or tuple one, only read here, in a temporary.
        if (dclnode->tag == ConstDclTag)
            return genlAddr(gen, ((ConstDclNode*)dclnode)->value);
        genlDropFlagUse(gen, lval);
        return genlVarSym(gen, (VarDclNode*)dclnode);
    }
    switch (lval->tag) {
    case DerefTag:
        return genlExpr(gen, ((StarNode *)lval)->vtexp);
    case ArrIndexTag:
    {
        FnCallNode *fncall = (FnCallNode *)lval;
        INode *objtype = iexpGetTypeDcl(fncall->objfn);
        // An index holding a seam is made first, and the place it indexes,
        // a plain path, is reached after the seam (awaitIsPath; flow's
        // pwPlace walks it in this order)
        LLVMValueRef *pre = gen->seams ? genlPreOf(gen, lval) : NULL;
        switch (objtype->tag) {
        case ArrayTag: {
            return genlArrayIndex(gen, fncall, (ArrayNode*)objtype, genlAddr(gen, fncall->objfn), pre);
        }
        case RefTag: {
            // A reference to a fixed-size array, indexed without an explicit
            // dereference. The reference's value is already the array's
            // address, so it is the GEP base rather than something to take the
            // address of. The bounds are the array type's own dimensions, so
            // they are compile-time constants as for any fixed array.
            ArrayNode *arraytype = (ArrayNode*)itypeGetTypeDcl(((RefNode*)objtype)->vtexp);
            // A reference to a vector: its lane, in the memory the reference holds
            if (arraytype->tag == VectorTag) {
                LLVMValueRef vecp = genlExpr(gen, fncall->objfn);
                LLVMValueRef index = pre ? pre[0] : genlExpr(gen, nodesGet(fncall->args, 0));
                return genlVectorLane(gen, (INode*)fncall, (INode*)arraytype, vecp, index);
            }
            assert(arraytype->tag == ArrayTag);
            return genlArrayIndex(gen, fncall, arraytype, genlExpr(gen, fncall->objfn), pre);
        }
        // A lane of a vector in memory, a local's or a field's
        case VectorTag: {
            LLVMValueRef vecp = genlAddr(gen, fncall->objfn);
            LLVMValueRef index = pre ? pre[0] : genlExpr(gen, nodesGet(fncall->args, 0));
            return genlVectorLane(gen, (INode*)fncall, objtype, vecp, index);
        }
        // An element of a slice, or of what a pointer points at, is reached by
        // arithmetic, which a kernel folds into an access chain or refuses
        // where it is written (genlgpu.c, genlGpuSite)
        case ArrayRefTag: {
            LLVMValueRef arrref = genlExpr(gen, fncall->objfn);
            LLVMValueRef count = LLVMBuildExtractValue(gen->builder, arrref, 1, "count");
            LLVMValueRef index = pre ? pre[0] : genlExpr(gen, nodesGet(fncall->args, 0));
            genlBoundsCheck(gen, (INode*)fncall, index, count);
            LLVMValueRef sliceptr = LLVMBuildExtractValue(gen->builder, arrref, 0, "sliceptr");
            LLVMValueRef elem = LLVMBuildGEP2(gen->builder, genlPointeeType(gen, objtype), sliceptr, &index, 1, "");
            genlGpuSite(gen, elem, (INode*)fncall);
            return elem;
        }
        case ArrayDerefTag: {
            StarNode *deref = (StarNode *)fncall->objfn;
            assert(deref->tag == DerefTag);
            LLVMValueRef arrref = genlExpr(gen, deref->vtexp);
            LLVMValueRef count = LLVMBuildExtractValue(gen->builder, arrref, 1, "count");
            LLVMValueRef index = pre ? pre[0] : genlExpr(gen, nodesGet(fncall->args, 0));
            genlBoundsCheck(gen, (INode*)fncall, index, count);
            LLVMValueRef sliceptr = LLVMBuildExtractValue(gen->builder, arrref, 0, "sliceptr");
            LLVMValueRef elem = LLVMBuildGEP2(gen->builder, genlPointeeType(gen, objtype), sliceptr, &index, 1, "");
            genlGpuSite(gen, elem, (INode*)fncall);
            return elem;
        }
        case PtrTag: {
            LLVMValueRef index = pre ? pre[0] : genlExpr(gen, nodesGet(fncall->args, 0));
            LLVMValueRef elem = LLVMBuildGEP2(gen->builder, genlPointeeType(gen, objtype), genlExpr(gen, fncall->objfn), &index, 1, "");
            genlGpuSite(gen, elem, (INode*)fncall);
            return elem;
        }
        default:
            // fnCallArrIndex is the only thing that builds an ArrIndexTag, and
            // it accepts exactly the five receiver types above
            errorUnreachable(lval, "an index whose receiver is not an array, slice or pointer");
            return NULL;
        }
    }
    case FldAccessTag:
    {
        FnCallNode *fncall = (FnCallNode *)lval;
        if (isNameUseNode(fncall->methfld)) {
            FieldDclNode *flddcl = (FieldDclNode*)((NameUseNode*)fncall->methfld)->dclnode;
            // Under the nullable-pointer optimization the variant has no struct
            // at all: its one nameable field is the whole value, and the tag
            // field is anonymous, so no GEP is wanted or possible.
            if (genlIsNullablePtrField(fncall))
                return genlAddr(gen, fncall->objfn);
            INode *objtype = iexpGetTypeDcl(fncall->objfn);
            if (objtype->tag == VirtRefTag) {
                // Calculate address of virtual field pointed to by a virtual reference using vtable
                LLVMValueRef objVRef = genlExpr(gen, fncall->objfn);
                LLVMTypeRef vtabletype = ((StructNode*)itypeGetTypeDcl(genlPointee(objtype)))->vtable->llvmvtable;
                LLVMValueRef objpRef = LLVMBuildExtractValue(gen->builder, objVRef, 0, ""); // *u8
                LLVMValueRef vtable = LLVMBuildExtractValue(gen->builder, objVRef, 1, "");
                LLVMValueRef vtblfldp = LLVMBuildStructGEP2(gen->builder, vtabletype, vtable, flddcl->vtblidx, &flddcl->namesym->namestr); // *u32
                LLVMValueRef vtblfld = LLVMBuildLoad2(gen->builder, LLVMInt32TypeInContext(gen->context), vtblfldp, "");
                LLVMValueRef fldpRef = LLVMBuildGEP2(gen->builder, LLVMInt8TypeInContext(gen->context), objpRef, &vtblfld, 1, "");
                return LLVMBuildBitCast(gen->builder, fldpRef, LLVMPointerType(genlType(gen, flddcl->vtype), 0), "");
            }
            // A union member is at the union's address
            if (genlIsUnioncField(fncall))
                return genlAddr(gen, fncall->objfn);
            return LLVMBuildStructGEP2(gen->builder, genlType(gen, genlAddrType(fncall->objfn)), genlAddr(gen, fncall->objfn), flddcl->index, &flddcl->namesym->namestr);
        }
        // A tuple element is reached by index, which fnCallLowerIntField leaves
        // as the ULitNode the source wrote. UintNbrTag is that literal's *type*,
        // so testing for it never matched -- and with asserts compiled out,
        // control fell into the next case and read this node as a string literal.
        else if (fncall->methfld->tag == ULitTag) {
            ULitNode *ulit = (ULitNode*)fncall->methfld;
            return LLVMBuildStructGEP2(gen->builder, genlType(gen, genlAddrType(fncall->objfn)), genlAddr(gen, fncall->objfn), (unsigned int)ulit->uintlit, "");
        }
        // All three places that build a FldAccessTag set methfld to a member
        // name use or to the tuple index literal
        errorUnreachable(lval, "a field access naming neither a member nor a tuple index");
        return NULL;
    }
    case StringLitTag:
    {
        // The constant carries a NUL after the text, for C compatibility, but
        // neither the count of a '&str' nor the type [strlen] u8 of the text
        // taken as bytes counts it. The global is one byte longer than that
        // type, and its address is recast to a pointer to the type, so every
        // use sees the text's length and nothing more.
        // (Under opaque pointers the recast folds away; on a GPU target the
        // address is the flat one, genlFlatAddr.)
        SLitNode *strnode = (SLitNode *)lval;
        LLVMValueRef strconst = LLVMConstStringInContext2(gen->context, strnode->strlit, strnode->strlen, 0);
        LLVMValueRef sglobal = LLVMAddGlobal(gen->module, LLVMTypeOf(strconst), "string");
        LLVMSetLinkage(sglobal, LLVMInternalLinkage);
        LLVMSetGlobalConstant(sglobal, 1);
        // Cone promises no address for a literal: LLVM's constant merge folds equal ones
        LLVMSetUnnamedAddress(sglobal, LLVMGlobalUnnamedAddr);
        genlComdat(gen, sglobal);
        LLVMSetInitializer(sglobal, strconst);
        if (gen->opt->gpu)
            return genlFlatAddr(gen, sglobal);
        return LLVMConstBitCast(sglobal, LLVMPointerType(genlType(gen, strnode->vtype), 0));
    }
    case ArrayLitTag:
    {
        // An array literal whose every element is a constant is a constant array,
        // and its address is that of a constant global holding it, as a string
        // literal's is. borrowTypeCheck borrows it as a global constant on that
        // understanding. A constant one indexed at run time ('[1, 2, 5][n]') reads
        // from the same global. One with a computed element cannot be borrowed, so
        // it arrives only to be indexed, and is stored in an unnamed local for that.
        LLVMValueRef arrval = genlExpr(gen, lval);
        if (LLVMIsConstant(arrval)) {
            LLVMValueRef aglobal = LLVMAddGlobal(gen->module, LLVMTypeOf(arrval), "arraylit");
            LLVMSetLinkage(aglobal, LLVMInternalLinkage);
            LLVMSetGlobalConstant(aglobal, 1);
            // A 'const' is a value that may be duplicated per use, so the copies may merge
            LLVMSetUnnamedAddress(aglobal, LLVMGlobalUnnamedAddr);
            genlComdat(gen, aglobal);
            LLVMSetInitializer(aglobal, arrval);
            return genlFlatAddr(gen, aglobal);
        }
        LLVMValueRef temparray = genlAlloca(gen, LLVMTypeOf(arrval), "temparray");
        LLVMBuildStore(gen->builder, arrval, temparray);
        return temparray;
    }
    // A temporary indexed or read a field of is read where it is kept
    case TempTag:
        return genlTempKeep(gen, (TempNode *)lval, genlExpr(gen, ((TempNode *)lval)->exp));
    default: {
        INode *type = iexpGetTypeDcl(lval);
        if (type->tag == ArrayTag || type->tag == StructTag || type->tag == TTupleTag || type->tag == VectorTag) {
            // LLVM provides no useful way to get the address of an array not stored in memory,
            // such as an array returned by a function (an array literal is handled above)
            // So we hack it by storing in an unnamed local variable and return that address
            // A struct or tuple returned by a call arrives here when an array
            // field of it is indexed (make().m[1]): the index needs the array's
            // address, and the field's address needs its container's.
            // Assigning into or borrowing such a temporary is refused before now.
            LLVMValueRef temparray = genlAlloca(gen, genlType(gen, type), "temparray");
            LLVMBuildStore(gen->builder, genlExpr(gen, lval), temparray);
            return temparray;
        }
        errorUnreachable(lval, "a request for the address of a node that has none");
        return NULL;
    }
    }
}

static int genlAddrThroughRef(INode *lval);

// A value was just stored at 'lvalptr', the address of 'lval': where that is
// memory other code can reach -- through a reference or a pointer, a borrow's
// included -- rather than a local (a variable, or a field or element of one),
// each traced reference the value holds goes to its region's 'writeBarrier'.
// A local needs none: a collector that marks while the program runs traces
// every stack again, uninterrupted, before it ends its marking.
static void genlStoreBarrier(GenState *gen, INode *lval, LLVMValueRef lvalptr) {
    if (genlAddrThroughRef(lval))
        genlBarrierAt(gen, lvalptr, ((IExpNode *)lval)->vtype);
}

// Did the target of a store hold a value to release? A variable, or a part of
// a local's own value, did unless flow found it held none (FlagFirstAssign,
// FlagPartNoPrior); where that differs by path, the variable's drop flag
// decides (FlagDropTest). A place reached through a reference or a raw pointer
// always holds one: 'mem.writeRaw' is the write for memory that holds none.
static int genlStoreHeld(INode *lval) {
    if (isNameUseNode(lval) && isExpNode(lval))
        return !(lval->flags & FlagFirstAssign);
    // '*self = value' filling an init's self (flowNewSelfFill)
    if (lval->tag == DerefTag)
        return !(lval->flags & FlagFirstAssign);
    if (flowLvalRootVar(lval) != NULL)
        return !(lval->flags & FlagPartNoPrior);
    return 1;
}

// Does the release genlReleaseOwning makes of a value -- each owning reference
// in it -- cover everything its death does? Not for a tuple holding a value
// that finalizes, which dies in place instead.
static int genlOwnersOnly(INode *type) {
    INode *typedcl = itypeGetTypeDcl(type);
    if (typedcl->tag == RefTag || typedcl->tag == ArrayRefTag || typedcl->tag == VirtRefTag)
        return 1;
    if (typedcl->tag != TTupleTag)
        return 0;
    INode **elemp;
    uint32_t cnt;
    for (nodesFor(((TupleNode *)typedcl)->elems, cnt, elemp)) {
        if (itypeNeedsFinal(*elemp) && !(flowIsOwningType(*elemp) && genlOwnersOnly(*elemp)))
            return 0;
    }
    return 1;
}

// The variable whose drop flag a store over 'var' tests and sets: a match's
// binding by value stores into the matched value's own storage, so the
// variable owning that value (flowMatchInPlace)
static VarDclNode *genlStoreFlagVar(VarDclNode *var) {
    return var->tag == VarDclTag && flowMatchInPlace(var) ? flowDropOwner(var) : var;
}

// Store 'rval' into 'lval', whose address genlAddr has taken already
static void genlStoreTo(GenState *gen, INode *lval, LLVMValueRef lvalptr, LLVMValueRef rval);

// The value a '_' target takes is dropped at the end of the statement, as the
// value of an expression nothing takes is: kept in a slot of its own and
// finalized with the statement's other temporaries, newest first
static void genlDiscard(GenState *gen, INode *type, LLVMValueRef val) {
    if (type == NULL || type == unknownType || type == errorType || !itypeNeedsFinal(type))
        return;
    TempNode *temp = (TempNode *)memAllocBlk(sizeof(TempNode));
    memset(temp, 0, sizeof(TempNode));
    temp->tag = TempTag;
    temp->vtype = type;
    genlTempKeep(gen, temp, val);
}

// A value taken apart, 'x.(a, b)' (DestructNode): the named fields are read out
// of the value, and are the node's value; one name gives the field, two or more
// a tuple of them. The fields not named die with the statement, as a '_' target's
// value does (genlDiscard), in the order the value's own drop would have run
// them: a struct's, each field that finalizes and is not an owning reference in
// field order, then each owning reference in field order (genlStructDrop); a
// tuple's, element by element. The statement finalizes the newest first, so the
// last to die is kept first.
static LLVMValueRef genlDestruct(GenState *gen, DestructNode *node) {
    INode *objtype = iexpGetTypeDcl(node->exp);
    LLVMValueRef obj = genlExpr(gen, node->exp);
    uint32_t count = node->names->used;
    // A variant laid out as a nullable pointer has no struct: its one nameable
    // field is the whole value
    int whole = objtype->tag == StructTag && (objtype->flags & NullablePtr) != 0;
    LLVMValueRef result;
    if (count == 1)
        result = whole ? obj : LLVMBuildExtractValue(gen->builder, obj, node->index[0], "taken");
    else {
        result = LLVMGetUndef(genlType(gen, node->vtype));
        for (uint32_t pos = 0; pos < count; ++pos)
            result = LLVMBuildInsertValue(gen->builder, result,
                LLVMBuildExtractValue(gen->builder, obj, node->index[pos], "taken"), pos, "taken");
    }
    if (whole)
        return result;

    // The elements of the value that die with the statement, in the order they die
    uint32_t total = objtype->tag == TTupleTag ? ((TupleNode *)objtype)->elems->used
        : ((StructNode *)objtype)->fields.used;
    uint32_t *rest = (uint32_t *)memAllocBlk((total ? total : 1) * sizeof(uint32_t));
    INode **types = (INode **)memAllocBlk((total ? total : 1) * sizeof(INode *));
    uint32_t nrest = 0;
    INode **nodesp;
    uint32_t cnt;
    for (int owners = 0; owners <= (objtype->tag == StructTag ? 1 : 0); ++owners) {
        uint32_t pos = 0;
        if (objtype->tag == TTupleTag) {
            for (nodesFor(((TupleNode *)objtype)->elems, cnt, nodesp)) {
                uint32_t at = pos++;
                int named = 0;
                for (uint32_t i = 0; i < count; ++i)
                    named |= node->index[i] == at;
                if (!named && itypeNeedsFinal(*nodesp)) {
                    rest[nrest] = at;
                    types[nrest++] = *nodesp;
                }
            }
            break;
        }
        for (nodelistFor(&((StructNode *)objtype)->fields, cnt, nodesp)) {
            FieldDclNode *field = (FieldDclNode *)*nodesp;
            INode *fldtype = itypeGetTypeDcl(field->vtype);
            int isowner = (fldtype->tag == RefTag || fldtype->tag == VirtRefTag) && regionIsOwning(((RefNode *)fldtype)->region);
            int named = 0;
            for (uint32_t i = 0; i < count; ++i)
                named |= node->index[i] == field->index;
            if (named || isowner != owners || !itypeNeedsFinal(fldtype))
                continue;
            rest[nrest] = field->index;
            types[nrest++] = field->vtype;
        }
    }
    while (nrest > 0) {
        --nrest;
        genlDiscard(gen, types[nrest], LLVMBuildExtractValue(gen->builder, obj, rest[nrest], "rest"));
    }
    return result;
}

void genlStore(GenState *gen, INode *lval, LLVMValueRef rval) {
    if (assignIsAnon(lval)) {
        genlDiscard(gen, ((IExpNode*)lval)->vtype, rval);
        return;
    }
    genlStoreTo(gen, lval, genlAddr(gen, lval), rval);
}

static void genlStoreTo(GenState *gen, INode *lval, LLVMValueRef lvalptr, LLVMValueRef rval) {
    INode *lvaltype = ((IExpNode*)lval)->vtype;
    // The previous value is released exactly as scope exit would release it,
    // unless the target held none (genlStoreHeld)
    int owning = flowIsOwningType(lvaltype);
    if (genlStoreHeld(lval) && (owning || itypeNeedsFinal(lvaltype))) {
        VarDclNode *flagvar = NULL;
        if (lval->flags & FlagDropTest)
            flagvar = isNameUseNode(lval) && isExpNode(lval)
                ? genlStoreFlagVar((VarDclNode *)((NameUseNode *)lval)->dclnode) : flowLvalRootVar(lval);
        LLVMBasicBlockRef endblk = flagvar && flagvar->llvmflag ? genlDropFlagIf(gen, flagvar, DropFlagWhole) : NULL;
        if (owning && genlOwnersOnly(lvaltype))
            genlReleaseOwning(gen, LLVMBuildLoad2(gen->builder, genlType(gen, genlAddrType(lval)), lvalptr, "dealiasref"), lvaltype);
        else
            genlFinalizeAt(gen, lvalptr, lvaltype);
        if (endblk)
            genlDropFlagEnd(gen, endblk);
    }
    LLVMBuildStore(gen->builder, rval, lvalptr);
    genlStoreBarrier(gen, lval, lvalptr);
    // A flagged variable stored over whole holds its value now
    if (isNameUseNode(lval) && isExpNode(lval) && ((NameUseNode *)lval)->dclnode->tag == VarDclTag)
        genlDropFlagSet(gen, genlStoreFlagVar((VarDclNode *)((NameUseNode *)lval)->dclnode), DropFlagWhole);
}

// Whether the address genlAddr takes of 'lval' is reached through a reference
// or a pointer -- memory other code can write -- rather than lying in a local
// (a variable, or a field or element of one) or a temporary copy
static int genlAddrThroughRef(INode *lval) {
    if (isNameUseNode(lval) && isExpNode(lval))
        return 0;
    switch (lval->tag) {
    case DerefTag:
        return 1;
    case ArrIndexTag:
    {
        FnCallNode *fncall = (FnCallNode *)lval;
        return iexpGetTypeDcl(fncall->objfn)->tag == ArrayTag ? genlAddrThroughRef(fncall->objfn) : 1;
    }
    case FldAccessTag:
    {
        FnCallNode *fncall = (FnCallNode *)lval;
        return iexpGetTypeDcl(fncall->objfn)->tag == VirtRefTag ? 1 : genlAddrThroughRef(fncall->objfn);
    }
    default:
        return 0;
    }
}

// Is this expression a birth: a value that exists only as the instruction
// making it, not in any local, and that a collection during a later call of
// the same expression could miss? An allocation's result (rooted in a slot of
// its own while it is filled, genlallocref, and here once it is), a call's
// result, a value loaded from memory reached through a reference, the old value
// an exchange hands back, and a cast making a traced reference of a raw pointer
// are. A value loaded from a local is not: the local is a root already. Only
// one whose type holds a traced reference is rooted (genlRootBirth), so a
// program with none generates as it always did.
static int genlIsBirth(INode *node) {
    switch (node->tag) {
    case AllocateTag:
    case FnCallTag:
    case DerefTag:
    case SwapTag:
        break;
    case AssignTag:
        if (((AssignNode *)node)->assignType != LeftAssign)
            return 0;
        break;
    // A traced reference made from something that holds none: a raw pointer
    case CastTag:
        if (itypeHoldsRooted(((IExpNode *)((CastNode *)node)->exp)->vtype))
            return 0;
        break;
    case ArrIndexTag:
    case FldAccessTag:
        if ((node->flags & FlagBorrow) || !genlAddrThroughRef(node))
            return 0;
        break;
    default:
        return 0;
    }
    return itypeHoldsRooted(((IExpNode *)node)->vtype);
}

static LLVMValueRef genlTerm(GenState *gen, INode *termnode);

// Generate an expression's value; a birth of a traced reference is rooted
// as soon as it exists
LLVMValueRef genlExpr(GenState *gen, INode *termnode) {
    LLVMValueRef val = genlTerm(gen, termnode);
    if (gen->fn && genlIsBirth(termnode))
        genlRootBirth(gen, val, ((IExpNode *)termnode)->vtype);
    return val;
}

// Generate the value a local is about to be given, which nothing can collect
// before it is stored there: the local is its root, so it needs no birth slot
static LLVMValueRef genlExprForLocal(GenState *gen, INode *termnode) {
    return genlTerm(gen, termnode);
}

// Whether an assignment's target is a variable itself, whose own slot is a
// root. (A global is one too, but one never holds a traced reference.)
static int genlIsLocalName(INode *lval) {
    return isNameUseNode(lval) && isExpNode(lval)
        && ((NameUseNode *)lval)->dclnode->tag == VarDclTag;
}

// Generate a term
static LLVMValueRef genlTerm(GenState *gen, INode *termnode) {
    if (gen->opt->debuginfo && gen->fn) {
        LLVMMetadataRef loc = LLVMDIBuilderCreateDebugLocation(gen->context, 
            termnode->linenbr, (unsigned)(termnode->srcp-termnode->linep), LLVMGetSubprogram(gen->fn), NULL);
        LLVMValueRef val = LLVMMetadataAsValue(gen->context, loc);
        LLVMSetCurrentDebugLocation(gen->builder, val);
    }
    // A value name loads its variable, or recurses into its constant's value
    if (isNameUseNode(termnode) && isExpNode(termnode)) {
        VarDclNode *vardcl = (VarDclNode*)((NameUseNode *)termnode)->dclnode;
        if (vardcl->tag == VarDclTag) {
            // A variable named as the one variant it is known to hold is read as that
            // variant: its leading bytes
            LLVMTypeRef loadtype = genlType(gen, (termnode->flags & FlagNarrowed) ? ((IExpNode*)termnode)->vtype : vardcl->vtype);
            LLVMValueRef val = LLVMBuildLoad2(gen->builder, loadtype, genlVarSym(gen, vardcl), &vardcl->namesym->namestr);
            genlDropFlagUse(gen, termnode);
            return val;
        }
        else if (vardcl->tag == ConstDclTag) {
            ConstDclNode *constdcl = (ConstDclNode*)vardcl;
            return genlExpr(gen, constdcl->value);
        }
        else {
            errorUnreachable(termnode, "a name use bound to a declaration that is neither a variable nor a constant");
            return NULL;
        }
    }
    switch (termnode->tag) {
    case NilLitTag:
        return LLVMGetUndef(gen->emptyStructType);
    case NullLitTag:
        return LLVMConstPointerNull(genlType(gen, ((NullLitNode*)termnode)->vtype));
    case ULitTag:
    {
        // A literal holds its value in 64 bits, a negative one sign-extended
        // there even when its type is narrower. LLVMConstInt takes only a value
        // that fits the type: handed more bits, it keeps them, unchecked in a
        // release LLVM, and folding an extension of the constant reads them.
        litCheckDefaultRange((ULitNode*)termnode);
        LLVMTypeRef littype = genlType(gen, ((ULitNode*)termnode)->vtype);
        unsigned int width = LLVMGetIntTypeWidth(littype);
        uint64_t val = ((ULitNode*)termnode)->uintlit;
        if (width < 64)
            val &= (1ull << width) - 1;
        return LLVMConstInt(littype, val, 0);
    }
    case FLitTag:
        return LLVMConstReal(genlType(gen, ((FLitNode*)termnode)->vtype), ((FLitNode*)termnode)->floatlit);
    case ArrayLitTag:
    {
        ArrayNode *lit = (ArrayNode *)termnode;
        if (lit->nsizes > 1)
            return genlArrayLitScalars(gen, lit);
        INode *elemtype = nodesGet(((ArrayNode *)itypeGetTypeDcl(lit->vtype))->elems, 0);
        LLVMTypeRef elemtypellvm = genlType(gen, elemtype);
        // An array's contents repeating a computed value in a loop are built in
        // memory, the value evaluated there once for each element
        if (lit->repeats && !arrayLitIsLiteral(lit)) {
            LLVMTypeRef arraytype = genlType(gen, lit->vtype);
            LLVMValueRef temp = genlAlloca(gen, arraytype, "arraylit");
            genlArrayLitInto(gen, lit, temp, 0);
            return LLVMBuildLoad2(gen->builder, arraytype, temp, "");
        }
        uint32_t size = lit->elems->used;
        if (lit->dimens->used > 0) {
            // When array size specified for fill, use that
            INode *dimnode = nodesGet(lit->dimens, 0);
            while (isNameUseNode(dimnode) && isExpNode(dimnode))
                dimnode = ((ConstDclNode*)((NameUseNode*)dimnode)->dclnode)->value;
            assert(dimnode->tag == ULitTag);
            size = (uint32_t)((ULitNode*)dimnode)->uintlit;
        }
        else if (lit->repeats) {
            size = 0;
            for (uint32_t index = 0; index < lit->elems->used; ++index)
                size += lit->repeats[index];
        }
        // Each listed value once; a fill form's one value, or a constant an
        // array's contents repeat, stands for each element it fills
        LLVMValueRef *listed = (LLVMValueRef *)memAllocBlk(lit->elems->used * sizeof(LLVMValueRef *));
        genlExprsAcross(gen, lit->elems, listed);
        int allnull = 1;
        for (uint32_t index = 0; index < lit->elems->used; ++index)
            allnull = allnull && LLVMIsConstant(listed[index]) && LLVMIsNull(listed[index]);
        // Every element null is zeroinitializer, with no value for each element
        if (allnull && lit->elems->used > 0)
            return LLVMConstNull(LLVMArrayType(elemtypellvm, size));
        LLVMValueRef *values = (LLVMValueRef *)memAllocBlk(size * sizeof(LLVMValueRef *));
        LLVMValueRef *valuep = values;
        for (uint32_t index = 0; index < lit->elems->used; ++index) {
            uint32_t cnt = lit->dimens->used > 0 ? size : lit->repeats ? lit->repeats[index] : 1;
            while (cnt--)
                *valuep++ = listed[index];
        }
        // A constant aggregate's operands must themselves be constants, so an element
        // that is the result of an instruction -- a variable read, a call, an
        // allocation -- cannot go into LLVMConstArray. Build the array up with
        // insertvalue in that case, as a struct literal does. The constant array is
        // kept where every element qualifies: it is cheaper, and it is the only form
        // usable outside a function body.
        int allconst = 1;
        for (uint32_t index = 0; index < size; ++index) {
            if (!LLVMIsConstant(values[index])) {
                allconst = 0;
                break;
            }
        }
        if (allconst)
            return LLVMConstArray(elemtypellvm, values, size);
        LLVMValueRef arrayval = LLVMGetUndef(LLVMArrayType(elemtypellvm, size));
        for (uint32_t index = 0; index < size; ++index)
            arrayval = LLVMBuildInsertValue(gen->builder, arrayval, values[index], index, "arraylit");
        return arrayval;
    }
    case TypeLitTag:
    {
        FnCallNode *lit = (FnCallNode *)termnode;
        INode *littype = itypeGetTypeDcl(lit->vtype);
        uint32_t size = lit->args->used;
        if (littype->tag == StructTag) {
            // The type decides whether it is a nullable pointer (NullablePtr)
            // when it is first laid out (genlSetupTaggedTrait), which a literal
            // may be the first to ask for: a discarded 'ar.alloc(None[&mut T])'
            // read the flag before it was set and built a tag into a pointer
            genlType(gen, lit->vtype);
            if (littype->flags & NullablePtr) {
                // Special optimized logic for creating nullable ref/ptr value
                StructNode *strnode = (StructNode *)littype;
                LLVMTypeRef ptrtype = strnode->llvmtype;
                if (lit->args->used == 1) {
                    if (LLVMGetTypeKind(ptrtype) != LLVMPointerTypeKind) {
                        LLVMValueRef strval = LLVMGetUndef(ptrtype);
                        LLVMValueRef null = LLVMConstPointerNull(LLVMStructGetTypeAtIndex(ptrtype, 0));
                        return LLVMBuildInsertValue(gen->builder, strval, null, 0, "null");
                    }
                    return LLVMConstPointerNull(ptrtype);
                }
                else
                    return genlExpr(gen, nodesGet(lit->args, 1));
            }
            else if (((StructNode *)littype)->isunionc) {
                // Zero every byte, then store the one member's value over them
                LLVMValueRef val;
                genlExprsAcross(gen, lit->args, &val);
                LLVMTypeRef uniontype = genlType(gen, littype);
                LLVMValueRef temp = genlAlloca(gen, uniontype, "unionclit");
                LLVMBuildMemSet(gen->builder, temp, LLVMConstInt(LLVMInt8TypeInContext(gen->context), 0, 0),
                    genlSizeof(gen, littype), LLVMABIAlignmentOfType(gen->datalayout, uniontype));
                LLVMBuildStore(gen->builder, val, temp);
                return LLVMBuildLoad2(gen->builder, uniontype, temp, "unionc");
            }
            else {
                // Every field's value first, in order, then the struct of them
                LLVMValueRef *vals = (LLVMValueRef *)memAllocBlk((size ? size : 1) * sizeof(LLVMValueRef));
                genlExprsAcross(gen, lit->args, vals);
                LLVMValueRef strval = LLVMGetUndef(genlType(gen, littype));
                for (unsigned int pos = 0; pos < size; ++pos)
                    strval = LLVMBuildInsertValue(gen->builder, strval, vals[pos], pos, "literal");
                return strval;
            }
        }
        else if (littype->tag == IntNbrTag || littype->tag == UintNbrTag || littype->tag == FloatNbrTag) {
            // The one lane a field list on a vector picks, 'v.(1)', is a number made
            // of the vector and a position (a conversion has the number alone)
            if (lit->args->used > 1)
                return genlVectorConvert(gen, lit);
            return genlConvert(gen, nodesGet(lit->args, 0), lit->objfn, 0);
        }
        else if (littype->tag == VectorTag || littype->tag == ArrayTag) {
            return genlVectorConvert(gen, lit);
        }
        else {
            errorMsgNode((INode*)lit, ErrorBadTerm, "Unknown literal type to generate");
            return NULL;
        }
    }
    case NamedValTag:
        return genlExpr(gen, ((NamedValNode*)termnode)->val);
    case StringLitTag:
    {
        SLitNode *strnode = (SLitNode*)termnode;
        // The text as a '&imm str': the address of the constant, then the
        // count of its bytes, which leaves out the NUL after them
        if (itypeGetTypeDcl(strnode->vtype)->tag == RefTag) {
            LLVMValueRef fat = LLVMGetUndef(genlType(gen, strnode->vtype));
            fat = LLVMBuildInsertValue(gen->builder, fat, genlAddr(gen, termnode), 0, "strptr");
            return LLVMBuildInsertValue(gen->builder, fat,
                LLVMConstInt(genlType(gen, (INode*)usizeType), strnode->strlen, 0), 1, "strlen");
        }
        // The text filling a byte array (slitCoerce) is the constant of its bytes
        // alone, with no NUL: a load of the literal's global would not be a
        // constant, which a global's initializer needs when the literal is an
        // element of one array in another ('[ "abc", "def" ]' as an Array of Array)
        return LLVMConstStringInContext2(gen->context, strnode->strlit, strnode->strlen, 1);
    }
    case RefCountTag:
    {
        RefCountNode *anode = (RefCountNode*)termnode;
        LLVMValueRef val = genlExpr(gen, anode->exp);
        // Flow injects this node only for a counted reference (flowIsRcRef),
        // whose region's 'aliasRef' is called once per owner added
        RefNode *reftype = (RefNode*)iexpGetTypeDcl(termnode);
        if (reftype->tag == RefTag || reftype->tag == ArrayRefTag || reftype->tag == VirtRefTag)
            genlRegionAlias(gen, val, anode->amt, reftype);
        else if (reftype->tag == TTupleTag) {
            TupleNode *tuple = (TupleNode*)reftype;
            INode **nodesp;
            uint32_t cnt;
            unsigned index = 0;
            int16_t *countp = anode->counts;
            for (nodesFor(tuple->elems, cnt, nodesp)) {
                if (*countp != 0) {
                    LLVMValueRef elemval = LLVMBuildExtractValue(gen->builder, val, index, "");
                    if (flowIsRcRef(*nodesp))
                        genlRegionAlias(gen, elemval, *countp, (RefNode *)itypeGetTypeDcl(*nodesp));
                    else {
                        // An element holding counted references, as below
                        LLVMValueRef copy = genlAlloca(gen, LLVMTypeOf(elemval), "heldcopy");
                        LLVMBuildStore(gen->builder, elemval, copy);
                        genlAliasHeld(gen, copy, *nodesp, *countp);
                    }
                }
                ++index; ++countp;
            }
        }
        // A struct, an enum or an array holding counted references its death
        // releases (flowHeldCounted), reached through a copy of the value in
        // memory, since which of an enum's variants it holds is read from its tag
        else if (reftype->tag == StructTag || reftype->tag == ArrayTag) {
            LLVMValueRef copy = genlAlloca(gen, LLVMTypeOf(val), "heldcopy");
            LLVMBuildStore(gen->builder, val, copy);
            genlAliasHeld(gen, copy, (INode*)reftype, anode->amt);
        }
        return val;
    }
    case HollowTag:
    {
        // A reassignment's new value is evaluated before the old one goes, as
        // genlStore orders it; in a release list there is no new value
        HollowNode *hnode = (HollowNode*)termnode;
        LLVMValueRef val = hnode->exp ? genlExpr(gen, hnode->exp) : NULL;
        // Hollow on some paths only: its drop flag says whether it is here
        if (hnode->test && hnode->var->llvmflag) {
            LLVMBasicBlockRef endblk = genlDropFlagIf(gen, hnode->var, DropFlagHollow);
            genlHollowRelease(gen, hnode);
            genlDropFlagEnd(gen, endblk);
        }
        else
            genlHollowRelease(gen, hnode);
        return val;
    }
    case DropFlagTag:
    {
        genlDealiasNode(gen, termnode);
        return NULL;
    }
    case TempTag:
    {
        TempNode *temp = (TempNode *)termnode;
        LLVMValueRef val = genlExpr(gen, temp->exp);
        if (!temp->kept)
            genlTempKeep(gen, temp, val);
        return val;
    }
    case FnCallTag:
        return genlFnCall(gen, (FnCallNode *)termnode);
    case ArrIndexTag:
    {
        // A mask's lane is no place: the bit is taken from the mask's value
        if (vectorIsMaskLane(termnode))
            return genlMaskLane(gen, (FnCallNode *)termnode);

        // If no borrowing is involved, just get address of lval, then load value
        if (!(termnode->flags & FlagBorrow))
            return LLVMBuildLoad2(gen->builder, genlType(gen, genlAddrType(termnode)), genlAddr(gen, termnode), "");

        // If borrowing, the receiver is a reference. At the root of the chain
        // it is the borrow borrowReassocIndex made, '&v' in '&v[i]': shortcut
        // around it to index the place it borrows. Further out it is the
        // inner link, '&v[i]' in '&v[i][j]', whose value is the address of
        // the array it reached, indexed through as any reference is.
        FnCallNode *fncall = (FnCallNode *)termnode;
        if (fncall->objfn->tag == BorrowTag)
            fncall->objfn = ((RefNode *)fncall->objfn)->vtexp;
        if (termnode->flags & FlagRange) {
            // Its bounds holding a seam are made before the array or slice is reached
            if (genlNeedsPre(gen, termnode)) {
                Nodes *places = newNodes(1);
                nodesAdd(&places, termnode);
                uint32_t mark = genlPlacePre(gen, places);
                LLVMValueRef slice = genlSubslice(gen, fncall);
                genlPlacePreEnd(gen, mark);
                return slice;
            }
            return genlSubslice(gen, fncall);
        }
        return genlAddr(gen, termnode);
    }
    case FldAccessTag:
    {
        FnCallNode *fncall = (FnCallNode *)termnode;
        if (isNameUseNode(fncall->methfld)) {
            FieldDclNode *flddcl = (FieldDclNode*)((NameUseNode*)fncall->methfld)->dclnode;
            INode *objtyp = iexpGetTypeDcl(fncall->objfn);
            // See genlAddr: a nullable-pointer variant's field is the value
            if (genlIsNullablePtrField(fncall))
                return (termnode->flags & FlagBorrow) ? genlAddr(gen, fncall->objfn) : genlExpr(gen, fncall->objfn);
            if (objtyp->tag == VirtRefTag) {
                LLVMValueRef fldpRef = genlAddr(gen, termnode);
                return (termnode->flags & FlagBorrow) ? fldpRef : LLVMBuildLoad2(gen->builder, genlType(gen, flddcl->vtype), fldpRef, "");
            }
            else if (genlIsUnioncField(fncall)) {
                // A union member is read as its own type from the union's address
                if (termnode->flags & FlagBorrow)
                    return genlAddr(gen, fncall->objfn);
                LLVMValueRef unionp;
                if (fncall->objfn->tag == DerefTag)
                    unionp = genlAddr(gen, fncall->objfn);
                else {
                    LLVMValueRef value = genlExpr(gen, fncall->objfn);
                    unionp = genlAlloca(gen, LLVMTypeOf(value), "union");
                    LLVMBuildStore(gen->builder, value, unionp);
                }
                return LLVMBuildLoad2(gen->builder, genlType(gen, flddcl->vtype), unionp, &flddcl->namesym->namestr);
            }
            else if (termnode->flags & FlagBorrow) {
                return LLVMBuildStructGEP2(gen->builder, genlType(gen, genlAddrType(fncall->objfn)), genlAddr(gen, fncall->objfn), flddcl->index, &flddcl->namesym->namestr);
            }
            // A field read through a reference loads the field alone, from the
            // address a write to it would store to, rather than loading the
            // whole value to extract one field: the optimizer can then forward
            // a store to the field into a later read of it, as a region's
            // 'dealiasRef' needs when it tests the count it just wrote
            else if (fncall->objfn->tag == DerefTag) {
                LLVMTypeRef structype = genlType(gen, genlAddrType(fncall->objfn));
                LLVMValueRef fldp = LLVMBuildStructGEP2(gen->builder, structype, genlAddr(gen, fncall->objfn), flddcl->index, &flddcl->namesym->namestr);
                return LLVMBuildLoad2(gen->builder, LLVMStructGetTypeAtIndex(structype, flddcl->index), fldp, "");
            }
            else {
                return LLVMBuildExtractValue(gen->builder, genlExpr(gen, fncall->objfn), flddcl->index, &flddcl->namesym->namestr);
            }
        }
        else if (fncall->methfld->tag == ULitTag) {
            ULitNode *ulit = (ULitNode*)fncall->methfld;
            if (termnode->flags & FlagBorrow) {
                return LLVMBuildStructGEP2(gen->builder, genlType(gen, genlAddrType(fncall->objfn)), genlAddr(gen, fncall->objfn), (unsigned int)ulit->uintlit, "");
            }
            else {
                return LLVMBuildExtractValue(gen->builder, genlExpr(gen, fncall->objfn), (unsigned int)ulit->uintlit, "");
            }
        }
        // See genlAddr: methfld is a member name use or a tuple index literal
        errorUnreachable(termnode, "a field access naming neither a member nor a tuple index");
        return NULL;
    }
    case SwapTag:
    {
        SwapNode *node = (SwapNode*)termnode;
        INode *lval = node->lval;
        INode *rval = node->rval;
        // The right side holding a seam reaches its place first, and the
        // left, a plain path, after the seam (awaitWalk; flow's pwSwap)
        LLVMValueRef lvalptr, rvalptr;
        // Both holding one, the indexes of both are made first, the left
        // side's before the right's, and then both places are reached
        if (gen->seams && awaitWithin(rval) && awaitWithin(lval)) {
            Nodes *sides = newNodes(2);
            nodesAdd(&sides, lval);
            nodesAdd(&sides, rval);
            uint32_t mark = genlPlacePre(gen, sides);
            lvalptr = genlAddr(gen, lval);
            rvalptr = genlAddr(gen, rval);
            genlPlacePreEnd(gen, mark);
        }
        else if (gen->seams && awaitWithin(rval) && !awaitWithin(lval)) {
            rvalptr = genlAddr(gen, rval);
            lvalptr = genlAddr(gen, lval);
        }
        else {
            lvalptr = genlAddr(gen, lval);
            rvalptr = genlAddr(gen, rval);
        }
        LLVMValueRef rightval = LLVMBuildLoad2(gen->builder, genlType(gen, genlAddrType(rval)), rvalptr, "");
        LLVMValueRef leftval = LLVMBuildLoad2(gen->builder, genlType(gen, genlAddrType(lval)), lvalptr, "");
        LLVMBuildStore(gen->builder, rightval, lvalptr);
        LLVMBuildStore(gen->builder, leftval, rvalptr);
        genlStoreBarrier(gen, lval, lvalptr);
        genlStoreBarrier(gen, rval, rvalptr);
        return leftval;
    }
    case AssignTag:
    {
        AssignNode *node = (AssignNode*)termnode;
        INode *lval = node->lval;
        INode *rval = node->rval;
        // A value stored straight into a variable is rooted there, unless
        // the variable's old value is released first (genlStore), which may
        // run a finalizer, and so a collection, while the new one waits
        INode *lvaltype = ((IExpNode *)lval)->vtype;
        LLVMValueRef valueref = node->assignType != LeftAssign && genlIsLocalName(lval)
            && !itypeNeedsFinal(lvaltype)
            ? genlExprForLocal(gen, rval) : genlExpr(gen, rval);
        if (node->assignType == LeftAssign) {
            // Normal assignment, except value of expression is contents of lval before mutation
            LLVMValueRef lvalptr = genlAddr(gen, lval);
            LLVMValueRef leftval = LLVMBuildLoad2(gen->builder, genlType(gen, genlAddrType(lval)), lvalptr, "");
            LLVMBuildStore(gen->builder, valueref, lvalptr);
            genlStoreBarrier(gen, lval, lvalptr);
            if (genlIsLocalName(lval))
                genlDropFlagSet(gen, (VarDclNode *)((NameUseNode *)lval)->dclnode, DropFlagWhole);
            return leftval;
        }

        if (lval->tag != VTupleTag) {
            // One target takes the whole value, a value tuple included
            // A seam in the place, 'items[await i] = v': the value is made
            // first and waits in flight across the seam, and the place is
            // reached after it (flow's pwAssign)
            if (gen->seams && awaitWithin(lval)) {
                uint32_t mark = gen->flightcnt;
                INode *valtype = ((IExpNode *)rval)->vtype;
                LLVMValueRef slot = genlKeepAcross(gen, rval, valtype, valueref);
                LLVMValueRef lvalptr = genlAddr(gen, lval);
                valueref = genlKeptAcross(gen, slot, valueref, mark);
                genlStoreTo(gen, lval, lvalptr, valueref);
            }
            else
                genlStore(gen, lval, valueref); // simple assignment
        }
        else {
            // Parallel assignment: each lval to value in tuple struct
            TupleNode *ltuple = (TupleNode *)lval;
            INode **nodesp;
            uint32_t cnt;
            int index = 0;
            // A seam in the places: the value is made first and waits in flight
            // across them, the indexes of every place are made next, in the
            // order written, and the places are reached after the last seam
            uint32_t flightmark = gen->flightcnt;
            LLVMValueRef kept = NULL;
            uint32_t premark = gen->precnt;
            int early = gen->seams && awaitWithin(lval);
            if (early) {
                kept = genlKeepAcross(gen, rval, ((IExpNode *)rval)->vtype, valueref);
                premark = genlPlacePre(gen, ltuple->elems);
                valueref = genlKeptAcross(gen, kept, valueref, flightmark);
            }
            for (nodesFor(ltuple->elems, cnt, nodesp)) {
                genlStore(gen, *nodesp, LLVMBuildExtractValue(gen->builder, valueref, index++, ""));
            }
            if (early)
                genlPlacePreEnd(gen, premark);
        }
        return valueref;
    }
    case VTupleTag:
    {
        // Load only: Creates an ad hoc struct to hold the tuple's values
        // Every element's value first, in order, then the tuple of them
        TupleNode *tuple = (TupleNode *)termnode;
        uint32_t size = tuple->elems->used;
        LLVMValueRef *vals = (LLVMValueRef *)memAllocBlk((size ? size : 1) * sizeof(LLVMValueRef));
        genlExprsAcross(gen, tuple->elems, vals);
        LLVMValueRef tupleval = LLVMGetUndef(genlType(gen, tuple->vtype));
        for (unsigned int pos = 0; pos < size; ++pos)
            tupleval = LLVMBuildInsertValue(gen->builder, tupleval, vals[pos], pos, "tuple");
        return tupleval;
    }
    case SizeofTag:
    {
        SizeofNode *node = (SizeofNode*)termnode;
        if (node->what == SizeofAlign)
            return genlAlignof(gen, node->type);
        if (node->what == SizeofOffset) {
            INode *offdcl = itypeGetTypeDcl(node->type);
            unsigned long long offset = offdcl->tag == StructTag && ((StructNode*)offdcl)->isunionc ? 0
                : LLVMOffsetOfElement(gen->datalayout, genlType(gen, node->type), node->field->index);
            return LLVMConstInt(genlType(gen, (INode*)usizeType), offset, 0);
        }
        return genlSizeof(gen, node->type);
    }
    case CastTag:
    {
        CastNode *node = (CastNode*)termnode;
        if (node->flags & FlagLockAcquire) {
            LLVMValueRef guard = genlLockGuard(gen, node->exp, (RefNode *)itypeGetTypeDcl(node->vtype), termnode);
            return guard ? guard
                : genlLockAcquire(gen, genlExpr(gen, node->exp), (RefNode *)itypeGetTypeDcl(node->vtype), termnode);
        }
        if (node->flags & FlagConvert)
            return genlConvert(gen, node->exp, node->vtype, (node->flags & FlagTraitBind) != 0);
        return genlRecast(gen, node->exp, node->vtype);
    }
    case IsTag:
    {
        return genlIsType(gen, (CastNode *)termnode);
    }
    case BorrowTag:
    {
        RefNode *anode = (RefNode*)termnode;
        // What a reference that carries a length points at has no address of
        // its own, only the reference: a borrow of it is that reference, as
        // '&*s' of a slice is the slice (an owner lent as a borrow, a reborrow)
        if (refIsFat((RefNode*)itypeGetTypeDcl(anode->vtype))) {
            if (anode->vtexp->tag != DerefTag) {
                errorUnreachable(termnode, "a borrow of a body whose length a reference carries, other than through that reference");
                return NULL;
            }
            return genlExpr(gen, ((StarNode*)anode->vtexp)->vtexp);
        }
        return genlAddr(gen, anode->vtexp);
    }
    case ArrayBorrowTag:
    {
        RefNode *anode = (RefNode*)termnode;
        RefNode *reftype = (RefNode *)anode->vtype;
        INode *arraytype = itypeGetTypeDcl(((IExpNode*)anode->vtexp)->vtype);
        if (arraytype->tag == ArrayTag) {
            LLVMValueRef tupleval = LLVMGetUndef(genlType(gen, (INode*)reftype));
            LLVMTypeRef ptrtype = LLVMPointerType(genlType(gen, reftype->vtexp), 0);
            LLVMValueRef ptr = LLVMBuildBitCast(gen->builder, genlAddr(gen, anode->vtexp), ptrtype, "fatptr");
            tupleval = LLVMBuildInsertValue(gen->builder, tupleval, ptr, 0, "fatptr");
            LLVMValueRef size = LLVMConstInt(genlType(gen, (INode*)usizeType), arrayDim1(arraytype), 0);
            return LLVMBuildInsertValue(gen->builder, tupleval, size, 1, "fatsize");
        }
        else if (arraytype->tag == ArrayDerefTag) {
            return genlExpr(gen, ((StarNode*)anode->vtexp)->vtexp);
        }
        else {
            // Build fat pointer slice to a single element
            LLVMValueRef tupleval = LLVMGetUndef(genlType(gen, (INode*)reftype));
            tupleval = LLVMBuildInsertValue(gen->builder, tupleval, genlAddr(gen, anode->vtexp), 0, "fatptr");
            LLVMValueRef size = LLVMConstInt(genlType(gen, (INode*)usizeType), 1, 0);
            return LLVMBuildInsertValue(gen->builder, tupleval, size, 1, "fatsize");
        }
    }
    case AllocateTag:
        return genlallocref(gen, (RefNode*)termnode);
    case DerefTag:
    {
        INode *ref = ((StarNode*)termnode)->vtexp;
        return LLVMBuildLoad2(gen->builder, genlPointeeType(gen, ((IExpNode*)ref)->vtype), genlExpr(gen, ref), "deref");
    }
    case OrLogicTag: case AndLogicTag:
        return genlLogic(gen, (LogicNode*)termnode);
    case NotLogicTag:
        return genlNot(gen, (LogicNode*)termnode);
    case DestructTag:
        return genlDestruct(gen, (DestructNode*)termnode);
    case VarDclTag:
        return genlLocalVar(gen, (VarDclNode*)termnode); break;
    case BlockTag:
        return genlBlock(gen, (BlockNode*)termnode); break;
    case IfTag:
        return genlIf(gen, (IfNode*)termnode); break;
    case AwaitTag:
        return genlAwait(gen, (AwaitNode*)termnode);
    case YieldTag:
        return genlYield(gen, (YieldNode*)termnode);
    case AwaitReplyTag:
        return genlAwaitReply(gen, (AwaitReplyNode*)termnode);
    default:
        errorUnreachable(termnode, "an expression node code generation has no case for");
        return NULL;
    }
}
