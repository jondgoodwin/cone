/** Allocator generation via LLVM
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

#include <llvm-c/Target.h>
#include <llvm-c/Analysis.h>
#include <llvm-c/BitWriter.h>

#include <stdio.h>
#include <string.h>
#include <assert.h>

// The enum 'vtype' is a variant of, or NULL for any other type
static StructNode *genlVariantEnum(INode *vtype) {
    INode *dcl = itypeGetTypeDcl(vtype);
    if (dcl->tag != StructTag)
        return NULL;
    INode *base = ((StructNode *)dcl)->basetrait ? itypeGetTypeDcl(((StructNode *)dcl)->basetrait) : NULL;
    return (base && base->tag == StructTag && (base->flags & EnumType)) ? (StructNode *)base : NULL;
}

// The alignment a value of 'vtype' has in an allocation, and in its type record.
// A variant is placed at its enum's alignment, which is never less than its own:
// the value then sits at one offset in the block however the reference reached it
// (as the variant, as the enum, or through a virtual reference whose vtable names
// the variant by the tag), since all the header part has to know is the type's
// enum. A variant laid out alone is padded, a little, to get there.
static unsigned genlAllocAlign(GenState *gen, INode *vtype) {
    unsigned align = LLVMABIAlignmentOfType(gen->datalayout, genlType(gen, vtype));
    StructNode *enumnode = genlVariantEnum(vtype);
    if (enumnode) {
        unsigned enumalign = LLVMABIAlignmentOfType(gen->datalayout, genlType(gen, (INode *)enumnode));
        if (enumalign > align)
            align = enumalign;
    }
    return align;
}

// The type of an allocation's value field. A variant whose enum is more strictly
// aligned than it is gets a zero-length array of the enum before it, which raises
// the field's alignment to the enum's (genlAllocAlign) and so where it starts.
static LLVMTypeRef genlAllocValueType(GenState *gen, INode *vtype) {
    LLVMTypeRef valtype = genlType(gen, vtype);
    StructNode *enumnode = genlVariantEnum(vtype);
    if (enumnode == NULL)
        return valtype;
    LLVMTypeRef enumtype = genlType(gen, (INode *)enumnode);
    if (LLVMABIAlignmentOfType(gen->datalayout, enumtype) <= LLVMABIAlignmentOfType(gen->datalayout, valtype))
        return valtype;
    LLVMTypeRef parts[2];
    parts[0] = LLVMArrayType(enumtype, 0);
    parts[1] = valtype;
    return LLVMStructTypeInContext(gen->context, parts, 2, 0);
}

// Build an owning reference's allocation layout, the first time it is asked
// for. Only an allocation and a region header read it; generating the
// reference's own type does not, since that would generate its pointee there.
void genlRefTypeSetup(GenState *gen, RefNode *reftype) {
    if (reftype->region->tag == BorrowRegTag)
        return;

    RefTypeInfo *refinfo = reftype->typeinfo;
    if (refinfo->structype)
        return;

    // Build composite struct, with "fields" for region, perm, and vtype. A
    // body whose length the reference carries has no size to lay out: the
    // header is followed by its first element, and the elements run on from there
    LLVMTypeRef field_types[3];
    LLVMTypeRef *fieldtypep = &field_types[0];
    *fieldtypep++ = genlType(gen, reftype->region);
    *fieldtypep++ = genlType(gen, reftype->perm);
    INode *elemtype = itypeLenBodyElem(reftype->vtexp);
    *fieldtypep = genlAllocValueType(gen, elemtype ? elemtype : reftype->vtexp);
    LLVMTypeRef structype = LLVMStructCreateNamed(gen->context, "refstruct");
    LLVMStructSetBody(structype, field_types, 3, 0);
    refinfo->structype = structype;

    refinfo->ptrstructype = LLVMPointerType(structype, 0);
}


// The pointer a release routine works on. A thin reference is its pointer;
// a virtual reference's is its object pointer, its fat pointer's first word,
// and so is the pointer of a reference that carries a length.
static LLVMValueRef genlRefPtr(GenState *gen, LLVMValueRef ref, RefNode *refnode) {
    if (refnode->tag == VirtRefTag || refIsFat(refnode))
        return LLVMBuildExtractValue(gen->builder, ref, 0, "objptr");
    return ref;
}

// Is this type an owning reference, single or virtual, into a region?
static int genlIsOwningRef(INode *typedcl) {
    return (typedcl->tag == RefTag || typedcl->tag == VirtRefTag)
        && regionIsOwning(((RefNode *)typedcl)->region);
}

static void genlEnumDrop(GenState *gen, FnDclNode *fnnode);

// Call a type's drop on the value at 'valptr'. The pointer is recast to the
// drop's parameter type: a variant laid out as a nullable pointer is reached
// through a pointer to its enum, which is the pointer the variant is.
static void genlCallDrop(GenState *gen, INode *dropfn, LLVMValueRef valptr) {
    FnDclNode *fndcl = (FnDclNode *)dropfn;
    if (!(fndcl->flags & FlagInline) && fndcl->llvmvar != NULL) {
        LLVMTypeRef parmtype = LLVMTypeOf(LLVMGetParam(fndcl->llvmvar, 0));
        if (LLVMTypeOf(valptr) != parmtype)
            valptr = LLVMBuildBitCast(gen->builder, valptr, parmtype, "dropself");
    }
    genlFnCallInternal(gen, SimpleDispatch, dropfn, 1, &valptr, NULL);
}

// Do 'act' to each of 'count' elements of type 'elemtype', the first at
// 'firstptr', in element order: a fixed-size array's. A loop, since the
// optimizer pipeline runs no loop pass that would undo an unrolling, and a
// count of zero does nothing.
typedef void (*GenlElemAct)(GenState *gen, LLVMValueRef elemptr, INode *elemtype, long long amount);
static void genlEachElem(GenState *gen, LLVMValueRef firstptr, LLVMValueRef count, INode *elemtype,
    GenlElemAct act, long long amount) {
    LLVMTypeRef usize = genlType(gen, (INode*)usizeType);
    LLVMTypeRef elemllvm = genlType(gen, elemtype);
    LLVMBasicBlockRef entryblk = LLVMGetInsertBlock(gen->builder);
    LLVMBasicBlockRef doneblk = genlInsertBlock(gen, "elemsdone");
    LLVMBasicBlockRef loopblk = genlInsertBlock(gen, "eachelem");
    LLVMValueRef none = LLVMBuildICmp(gen->builder, LLVMIntEQ, count, LLVMConstInt(usize, 0, 0), "noelems");
    LLVMBuildCondBr(gen->builder, none, doneblk, loopblk);
    LLVMPositionBuilderAtEnd(gen->builder, loopblk);
    LLVMValueRef index = LLVMBuildPhi(gen->builder, usize, "elemindex");
    act(gen, LLVMBuildGEP2(gen->builder, elemllvm, firstptr, &index, 1, "elem"), elemtype, amount);
    LLVMValueRef next = LLVMBuildAdd(gen->builder, index, LLVMConstInt(usize, 1, 0), "elemnext");
    LLVMValueRef more = LLVMBuildICmp(gen->builder, LLVMIntULT, next, count, "elemmore");
    // What was done to the element may have split the loop's block, so the
    // back edge leaves from wherever the builder is now
    LLVMBasicBlockRef loopend = LLVMGetInsertBlock(gen->builder);
    LLVMBuildCondBr(gen->builder, more, loopblk, doneblk);
    LLVMValueRef incoming[2] = { LLVMConstInt(usize, 0, 0), next };
    LLVMBasicBlockRef fromblks[2] = { entryblk, loopend };
    LLVMAddIncoming(index, incoming, fromblks, 2);
    LLVMPositionBuilderAtEnd(gen->builder, doneblk);
}

// The first element of the fixed-size array at 'arrptr', and how many it has
static LLVMValueRef genlArrayFirst(GenState *gen, LLVMValueRef arrptr, INode *arraytype, LLVMValueRef *count) {
    LLVMTypeRef arrllvm = genlType(gen, arraytype);
    *count = LLVMConstInt(genlType(gen, (INode*)usizeType), LLVMGetArrayLength(arrllvm), 0);
    LLVMValueRef zeros[2];
    zeros[0] = zeros[1] = LLVMConstInt(LLVMInt32TypeInContext(gen->context), 0, 0);
    return LLVMBuildGEP2(gen->builder, arrllvm, arrptr, zeros, 2, "first");
}

static void genlFinalizeElem(GenState *gen, LLVMValueRef elemptr, INode *elemtype, long long amount) {
    genlFinalizeAt(gen, elemptr, elemtype);
}

// Finalize the value of type 'vtype' at 'valptr' where it sits, as its death
// would, without giving its memory back: the 'finalize' intrinsic, a local's
// death as its scope ends, a field's inside its holder's drop, and what an
// owning reference's death does to the value it points at before the region's
// 'free'. An owning reference is released. A struct or an enum runs its drop:
// the whole of its death, its owners' release included (genlStructDrop,
// genlEnumDrop). A tuple finalizes each element in order, and an array each
// element in element order, as a struct does its fields. A type for which
// itypeNeedsFinal is false generates nothing.
void genlFinalizeAt(GenState *gen, LLVMValueRef valptr, INode *vtype) {
    INode *typedcl = itypeGetTypeDcl(vtype);
    switch (typedcl->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        if (regionIsOwning(((RefNode *)typedcl)->region))
            genlReleaseOwning(gen, LLVMBuildLoad2(gen->builder, genlType(gen, typedcl), valptr, "finalref"), typedcl);
        return;
    case TTupleTag:
    {
        LLVMTypeRef tupllvm = genlType(gen, typedcl);
        INode **elemp;
        uint32_t cnt;
        unsigned index = 0;
        for (nodesFor(((TupleNode *)typedcl)->elems, cnt, elemp)) {
            if (itypeNeedsFinal(*elemp))
                genlFinalizeAt(gen, LLVMBuildStructGEP2(gen->builder, tupllvm, valptr, index, "tupelem"), *elemp);
            ++index;
        }
        return;
    }
    case ArrayTag:
    {
        INode *elemtype = arrayElemType(typedcl);
        if (!itypeNeedsFinal(elemtype))
            return;
        LLVMValueRef count;
        LLVMValueRef first = genlArrayFirst(gen, valptr, typedcl, &count);
        genlEachElem(gen, first, count, elemtype, genlFinalizeElem, 0);
        return;
    }
    default:
    {
        INode *dropfn = itypeGetDropFnDcl(typedcl);
        if (dropfn)
            genlCallDrop(gen, dropfn, valptr);
        return;
    }
    }
}

// The body of a struct's drop (structSetDropFn), the value 'self' points at
// dying in place in the ruled order [Jon 26 Sep]: its own 'final' and, for a
// variant keeping its enum's, the enum's -- the calls type check built as the
// body -- then each field that needs finalizing, in field order
// (genlFinalizeAt: a struct's or an enum's drop, a tuple's or an array's
// elements), then each owning reference a field holds, released in field order.
// A variant laid out as a nullable pointer is only its reference: 'self' points
// at the pointer, and releasing it is all there is.
static void genlStructDrop(GenState *gen, FnDclNode *fnnode) {
    StructNode *strnode = (StructNode*)fnnode->dclinfo.owner;
    // A variant's layout, nullable pointer or not, is its enum's decision
    INode *enumnode = strnode->basetrait ? itypeGetTypeDcl(strnode->basetrait) : NULL;
    if (enumnode && enumnode->tag == StructTag && (enumnode->flags & EnumType))
        genlType(gen, enumnode);
    LLVMTypeRef strtype = genlType(gen, (INode*)strnode);
    LLVMValueRef selfptr = LLVMGetParam(gen->fn, 0);
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(((BlockNode *)fnnode->value)->stmts, cnt, nodesp))
        genlExpr(gen, *nodesp);

    if (strnode->flags & NullablePtr) {
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            INode *fldtype = itypeGetTypeDcl(((FieldDclNode *)*nodesp)->vtype);
            if (flowIsOwningType(fldtype)) {
                LLVMTypeRef refllvm = genlType(gen, fldtype);
                LLVMValueRef refptr = LLVMBuildBitCast(gen->builder, selfptr, LLVMPointerType(refllvm, 0), "nullable");
                genlReleaseOwning(gen, LLVMBuildLoad2(gen->builder, refllvm, refptr, "nullableref"), fldtype);
            }
        }
        return;
    }
    // The fields that finalize, then the owners
    for (int owners = 0; owners <= 1; ++owners) {
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            FieldDclNode *field = (FieldDclNode *)*nodesp;
            // Resolved, because a field's declared type may be a name standing
            // for the reference type rather than the reference type itself
            INode *fldtype = itypeGetTypeDcl(field->vtype);
            int isowner = genlIsOwningRef(fldtype);
            if (isowner != owners || !itypeNeedsFinal(fldtype))
                continue;
            genlFinalizeAt(gen, LLVMBuildStructGEP2(gen->builder, strtype, selfptr, field->index, &field->namesym->namestr), fldtype);
        }
    }
}

// The body of a drop the compiler gave a type (structIsGeneratedDropFn), built
// from the type's layout. No expression gives its calls a place, so each is
// placed at the type, where the drop was made (a call with none fails
// verification in debug).
void genlTypeDrop(GenState *gen, FnDclNode *fnnode) {
    StructNode *owner = (StructNode*)fnnode->dclinfo.owner;
    if (gen->opt->debuginfo) {
        LLVMMetadataRef loc = LLVMDIBuilderCreateDebugLocation(gen->context,
            fnnode->linenbr, (unsigned)(fnnode->srcp - fnnode->linep), LLVMGetSubprogram(gen->fn), NULL);
        LLVMSetCurrentDebugLocation(gen->builder, LLVMMetadataAsValue(gen->context, loc));
    }
    if (owner->flags & EnumType)
        genlEnumDrop(gen, fnnode);
    else
        genlStructDrop(gen, fnnode);
    // A function returning nothing returns the empty value, as a 'return' does
    LLVMBuildRet(gen->builder, LLVMGetUndef(gen->emptyStructType));
}

// The fields of core's TypeRecord, in the order the compiler fills them
enum TypeRecordField {
    TypeRecSize,        // usize: the value's size
    TypeRecAlign,       // usize: the value's alignment
    TypeRecFinalize,    // &fn(p *u8): the value's death in place, less any free
    TypeRecTrace,       // &fn(p *u8, mode u32): its traced references, each handed to its region's 'mark'
    TypeRecFlags,       // u32: TypeRecFlagFinal, TypeRecFlagTraced
    TypeRecFieldCount
};
#define TypeRecFlagFinal  1u    // finalizing the value does something
#define TypeRecFlagTraced 2u    // the value holds a traced reference (itypeHoldsTraced)

// A function of type 'fntype' (a record slot's) that does nothing, one per
// object and slot, remembered at '*memo': 'cone.tyrec.nothing', what a
// record's finalizer is for a type with nothing to finalize, and
// 'cone.tyrec.untraced', what its trace is for a type holding no traced
// reference, so neither slot is ever null
static LLVMValueRef genlTypeRecNothing(GenState *gen, LLVMTypeRef fntype, LLVMValueRef *memo, char *name) {
    if (*memo)
        return *memo;
    LLVMValueRef fn = LLVMAddFunction(gen->module, name, fntype);
    LLVMSetLinkage(fn, LLVMPrivateLinkage);
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(gen->context);
    LLVMPositionBuilderAtEnd(builder, LLVMAppendBasicBlockInContext(gen->context, fn, "entry"));
    LLVMBuildRet(builder, LLVMGetUndef(LLVMGetReturnType(fntype)));
    LLVMDisposeBuilder(builder);
    return *memo = fn;
}

static LLVMValueRef genlRegionHeader(GenState *gen, LLVMValueRef valptr, RefNode *refnode);

// The mode the trace being expanded was called in, handed on to each 'mark'
// that takes it; set around genlTraceAt's walk, which genlEachElem's action
// cannot be handed
static LLVMValueRef genlTraceMode = NULL;

// Set around genlBarrierAt's walk, which is the trace's walk handing each
// reference to its region's 'writeBarrier' instead of its 'mark'
static int genlTraceBarrier = 0;

// Whether the walk goes into a part of this type: one holding a traced
// reference for a trace, one holding a barriered reference for a barrier
static int genlTraceWants(INode *type) {
    return genlTraceBarrier ? itypeHoldsBarriered(type) : itypeHoldsTraced(type);
}

// A traced reference is handed to its region's 'mark' as the header of what it
// points at -- with, where 'mark' asks for them, the reference's permission,
// a constant (its PermNode flags: MayRead 1, MayWrite 2, MayAlias 4,
// MayAliasWrite 8, RaceSafe 16, MayIntRefSum 32, IsLockless 64), and the mode
// the trace was called in. A null reference (a root not yet assigned, an
// absent option) is passed over. Walked for a barrier, the header goes to the
// region's 'writeBarrier' instead, where it has one.
static void genlTraceRef(GenState *gen, LLVMValueRef refptr, RefNode *refnode) {
    if (genlTraceBarrier && !regionHasBarrier(refnode->region))
        return;
    FnDclNode *markmeth = regionMethod(refnode->region, genlTraceBarrier ? writeBarrierMethodName : markMethodName);
    LLVMValueRef ref = LLVMBuildLoad2(gen->builder, genlType(gen, (INode*)refnode), refptr, "tracedref");
    // A reference that carries a length is traced by its pointer
    if (refIsFat(refnode))
        ref = LLVMBuildExtractValue(gen->builder, ref, 0, "tracedptr");
    // Each is placed just after the current block, so the mark lands before its join
    LLVMBasicBlockRef doneblk = genlInsertBlock(gen, genlTraceBarrier ? "barriered" : "marked");
    LLVMBasicBlockRef markblk = genlInsertBlock(gen, genlTraceBarrier ? "barrier" : "mark");
    LLVMBuildCondBr(gen->builder, LLVMBuildIsNotNull(gen->builder, ref, "present"), markblk, doneblk);
    LLVMPositionBuilderAtEnd(gen->builder, markblk);
    LLVMValueRef args[4];
    uint32_t nargs = 1;
    args[0] = genlRegionHeader(gen, ref, refnode);
    // 'mark' is also handed the slot the reference is stored in, which a
    // collector that moves what it points at rewrites
    if (!genlTraceBarrier)
        args[nargs++] = refptr;
    if (!genlTraceBarrier && regionMarkTakesContext(refnode->region)) {
        INode *perm = itypeGetTypeDcl(refnode->perm);
        LLVMTypeRef u32 = LLVMInt32TypeInContext(gen->context);
        args[nargs++] = LLVMConstInt(u32, perm->tag == PermTag ? permGetFlags(perm) : 0, 0);
        args[nargs++] = genlTraceMode;
    }
    genlFnCallInternal(gen, SimpleDispatch, (INode*)markmeth, nargs, args, NULL);
    LLVMBuildBr(gen->builder, doneblk);
    LLVMPositionBuilderAtEnd(gen->builder, doneblk);
}

static void genlTraceWalk(GenState *gen, LLVMValueRef valptr, INode *vtype);

static void genlTraceElem(GenState *gen, LLVMValueRef elemptr, INode *elemtype, long long amount) {
    genlTraceWalk(gen, elemptr, elemtype);
}

static LLVMTypeRef genlTypeRecSlotFnType(GenState *gen, StructNode *recnode, unsigned index);

// The trace function in the type record of 'vtype', loaded from it, and its
// function type. Called, not expanded, so a type that reaches itself through an
// owner ('next Rc[Node]') traces in a finite function.
static LLVMValueRef genlTraceFnOf(GenState *gen, INode *vtype, LLVMTypeRef *fntype) {
    StructNode *recnode = typeRecordStruct();
    if (recnode == NULL)
        errorExit(ExitGen, "Internal error: a trace passes through an owner, and core declares no 'mem.typeRecord' whose TypeRecord holds each type's trace");
    LLVMValueRef record = genlTypeRecordOf(gen, vtype, recnode);
    *fntype = genlTypeRecSlotFnType(gen, recnode, TypeRecTrace);
    LLVMValueRef slot = LLVMBuildStructGEP2(gen->builder, genlType(gen, (INode *)recnode), record, TypeRecTrace, "tracefnp");
    return LLVMBuildLoad2(gen->builder, LLVMPointerTypeInContext(gen->context, 0), slot, "tracefn");
}

// A trace reaches an owning reference of a region that is not traced ('Rc',
// 'Uni'), whose value holds a traced reference: it passes through to the value,
// once per collection where the region has several owners and says so ('visit',
// called with the trace's mode, the collection's epoch), by the value's type's
// own trace. A null reference is passed over.
static void genlTraceThrough(GenState *gen, LLVMValueRef refptr, RefNode *refnode) {
    LLVMValueRef ref = LLVMBuildLoad2(gen->builder, genlType(gen, (INode*)refnode), refptr, "ownedref");
    // An owner of an array body carries its count: the elements are walked one by one
    LLVMValueRef count = NULL;
    if (refIsFat(refnode)) {
        count = LLVMBuildExtractValue(gen->builder, ref, 1, "ownedcount");
        ref = LLVMBuildExtractValue(gen->builder, ref, 0, "ownedptr");
    }
    LLVMBasicBlockRef doneblk = genlInsertBlock(gen, "passed");
    LLVMBasicBlockRef passblk = genlInsertBlock(gen, "pass");
    LLVMBuildCondBr(gen->builder, LLVMBuildIsNotNull(gen->builder, ref, "present"), passblk, doneblk);
    LLVMPositionBuilderAtEnd(gen->builder, passblk);
    FnDclNode *visitmeth = regionMethod(refnode->region, visitMethodName);
    // (A barrier's walk is of an owner of an array body only, a store of the owner
    // handing over each element; there is no visit to make for it.)
    if (visitmeth && !genlTraceBarrier) {
        LLVMValueRef vargs[2];
        vargs[0] = genlRegionHeader(gen, ref, refnode);
        vargs[1] = genlTraceMode;
        LLVMValueRef first = genlFnCallInternal(gen, SimpleDispatch, (INode*)visitmeth, 2, vargs, NULL);
        if (LLVMGetIntTypeWidth(LLVMTypeOf(first)) != 1)
            first = LLVMBuildICmp(gen->builder, LLVMIntNE, first, LLVMConstNull(LLVMTypeOf(first)), "first");
        LLVMBasicBlockRef valueblk = genlInsertBlock(gen, "passvalue");
        LLVMBuildCondBr(gen->builder, first, valueblk, doneblk);
        LLVMPositionBuilderAtEnd(gen->builder, valueblk);
    }
    if (count != NULL) {
        INode *elemtype = itypeLenBodyElem(refnode->vtexp);
        if (genlTraceWants(elemtype))
            genlEachElem(gen, ref, count, elemtype, genlTraceElem, 0);
        LLVMBuildBr(gen->builder, doneblk);
        LLVMPositionBuilderAtEnd(gen->builder, doneblk);
        return;
    }
    LLVMTypeRef fntype;
    LLVMValueRef tracefn = genlTraceFnOf(gen, refnode->vtexp, &fntype);
    LLVMValueRef targs[2];
    targs[0] = ref;
    targs[1] = genlTraceMode;
    LLVMBuildCall2(gen->builder, fntype, tracefn, targs, 2, "");
    LLVMBuildBr(gen->builder, doneblk);
    LLVMPositionBuilderAtEnd(gen->builder, doneblk);
}

// An erased value, core's {p, rec}: a value whose type is known only by its
// type record, traced by that record's trace. Nothing, where it holds none.
static void genlTraceErased(GenState *gen, LLVMValueRef valptr, StructNode *strnode) {
    StructNode *recnode = typeRecordStruct();
    LLVMTypeRef strtype = genlType(gen, (INode *)strnode);
    LLVMTypeRef ptrtype = LLVMPointerTypeInContext(gen->context, 0);
    LLVMValueRef datap = LLVMBuildLoad2(gen->builder, ptrtype, LLVMBuildStructGEP2(gen->builder, strtype, valptr, 0, "erasedp"), "data");
    LLVMValueRef rec = LLVMBuildLoad2(gen->builder, ptrtype, LLVMBuildStructGEP2(gen->builder, strtype, valptr, 1, "erasedrec"), "rec");
    LLVMBasicBlockRef doneblk = genlInsertBlock(gen, "erased");
    LLVMBasicBlockRef traceblk = genlInsertBlock(gen, "erasedtrace");
    LLVMBuildCondBr(gen->builder, LLVMBuildIsNotNull(gen->builder, rec, "present"), traceblk, doneblk);
    LLVMPositionBuilderAtEnd(gen->builder, traceblk);
    LLVMTypeRef fntype = genlTypeRecSlotFnType(gen, recnode, TypeRecTrace);
    LLVMValueRef slot = LLVMBuildStructGEP2(gen->builder, genlType(gen, (INode *)recnode), rec, TypeRecTrace, "tracefnp");
    LLVMValueRef tracefn = LLVMBuildLoad2(gen->builder, ptrtype, slot, "tracefn");
    LLVMValueRef targs[2];
    targs[0] = datap;
    targs[1] = genlTraceMode;
    LLVMBuildCall2(gen->builder, fntype, tracefn, targs, 2, "");
    LLVMBuildBr(gen->builder, doneblk);
    LLVMPositionBuilderAtEnd(gen->builder, doneblk);
}

// The values a type declaring GcTraceElements holds where it points: its
// 'gcTraceElements' gives a cursor, which is run until its 'next' gives nothing,
// and each reference it gives -- the address of a value of 'elemtype' -- is
// traced as the value is.
static void genlTraceElements(GenState *gen, LLVMValueRef valptr, StructNode *strnode, INode *elemtype) {
    FnDclNode *elemsmeth = (FnDclNode *)iNsTypeFindFnField((INsTypeNode *)strnode, gcTraceElementsMethodName);
    StructNode *cursor = (StructNode *)itypeGetTypeDcl(((FnSigNode *)itypeGetTypeDcl(elemsmeth->vtype))->rettype);
    FnDclNode *nextmeth = (FnDclNode *)iNsTypeFindFnField((INsTypeNode *)cursor, nextName);
    genlType(gen, itypeGetTypeDcl(((FnSigNode *)itypeGetTypeDcl(nextmeth->vtype))->rettype));
    LLVMValueRef curptr = genlAlloca(gen, genlType(gen, (INode *)cursor), "elemcursor");
    LLVMValueRef selfarg = valptr;
    LLVMBuildStore(gen->builder, genlFnCallInternal(gen, SimpleDispatch, (INode *)elemsmeth, 1, &selfarg, NULL), curptr);

    LLVMBasicBlockRef doneblk = genlInsertBlock(gen, "elemsdone");
    LLVMBasicBlockRef elemblk = genlInsertBlock(gen, "elemsnext");
    LLVMBasicBlockRef headblk = genlInsertBlock(gen, "elemshead");
    LLVMBuildBr(gen->builder, headblk);
    LLVMPositionBuilderAtEnd(gen->builder, headblk);
    LLVMValueRef nextarg = curptr;
    LLVMValueRef item = genlFnCallInternal(gen, SimpleDispatch, (INode *)nextmeth, 1, &nextarg, NULL);
    // The Option of a reference is the reference, null for none
    if (LLVMGetTypeKind(LLVMTypeOf(item)) != LLVMPointerTypeKind)
        errorExit(ExitGen, "Internal error: a GcTraceElements type's cursor gave an Option of a reference that is not laid out as a nullable pointer");
    LLVMBuildCondBr(gen->builder, LLVMBuildIsNotNull(gen->builder, item, "more"), elemblk, doneblk);
    LLVMPositionBuilderAtEnd(gen->builder, elemblk);
    genlTraceWalk(gen, item, elemtype);
    LLVMBuildBr(gen->builder, headblk);
    LLVMPositionBuilderAtEnd(gen->builder, doneblk);
}

// The fields of the struct 'strnode' at 'valptr' that hold a traced reference,
// each traced where it sits
static void genlTraceFields(GenState *gen, LLVMValueRef valptr, StructNode *strnode) {
    LLVMTypeRef strtype = genlType(gen, (INode*)strnode);
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&strnode->fields, cnt, nodesp)) {
        FieldDclNode *field = (FieldDclNode *)*nodesp;
        if (genlTraceWants(field->vtype))
            genlTraceWalk(gen, LLVMBuildStructGEP2(gen->builder, strtype, valptr, field->index, &field->namesym->namestr), field->vtype);
    }
}

// A variant of a nullable-pointer enum, held as itself ('&Some[Gc[T]]' dereferenced,
// say), is laid out as its enum is: only its reference, at 'valptr', with no
// tag before it (genlStructDrop's layout)
static void genlTraceNullableVariant(GenState *gen, LLVMValueRef valptr, StructNode *variant) {
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&variant->fields, cnt, nodesp)) {
        if ((*nodesp)->flags & IsTagField)
            continue;
        INode *reftype = itypeGetTypeDcl(((FieldDclNode *)*nodesp)->vtype);
        if (genlTraceWants(reftype))
            genlTraceWalk(gen, valptr, reftype);
    }
}

// The value an enum (or a closed trait held by value) at 'valptr' holds is
// whichever variant its tag says, and only that variant's fields are traced:
// the same dispatch its generated drop makes (genlEnumDrop). The nullable
// pointer layout has no tag: the value is the one variant's reference, and
// null is the empty variant.
static void genlTraceVariants(GenState *gen, LLVMValueRef valptr, StructNode *enumnode) {
    INode **nodesp;
    uint32_t cnt;
    if (enumnode->flags & NullablePtr) {
        for (nodesFor(enumnode->derived, cnt, nodesp)) {
            StructNode *variant = (StructNode *)*nodesp;
            if (variant->fields.used != 2)
                continue;
            INode *reftype = itypeGetTypeDcl(((FieldDclNode *)nodelistGet(&variant->fields, 1))->vtype);
            if (genlTraceWants(reftype))
                genlTraceWalk(gen, valptr, reftype);
        }
        return;
    }
    FieldDclNode *tagfld = NULL;
    for (nodelistFor(&enumnode->fields, cnt, nodesp)) {
        if ((*nodesp)->flags & IsTagField)
            tagfld = (FieldDclNode*)*nodesp;
    }
    if (tagfld == NULL)
        return;
    LLVMTypeRef enumtype = genlType(gen, (INode*)enumnode);
    LLVMTypeRef tagtype = genlType(gen, tagfld->vtype);
    LLVMValueRef tagptr = LLVMBuildStructGEP2(gen->builder, enumtype, valptr, tagfld->index, "tagref");
    LLVMValueRef tag = LLVMBuildLoad2(gen->builder, tagtype, tagptr, "tag");
    LLVMBasicBlockRef doneblk = genlInsertBlock(gen, "tracedone");
    LLVMValueRef dispatch = LLVMBuildSwitch(gen->builder, tag, doneblk, enumnode->derived->used);
    for (nodesFor(enumnode->derived, cnt, nodesp)) {
        StructNode *variant = (StructNode *)*nodesp;
        if (!genlTraceWants((INode*)variant))
            continue;
        LLVMBasicBlockRef caseblk = genlInsertBlock(gen, "tracevariant");
        LLVMAddCase(dispatch, genlTagConst(tagtype, variant), caseblk);
        LLVMPositionBuilderAtEnd(gen->builder, caseblk);
        genlTraceFields(gen, valptr, variant);
        LLVMBuildBr(gen->builder, doneblk);
    }
    LLVMPositionBuilderAtEnd(gen->builder, doneblk);
}

// Walk the value of type 'vtype' at 'valptr', statically and completely, and
// hand each traced reference it holds inline to its region's 'mark': a
// reference into a traced region; a tuple's elements and a struct's fields
// that hold one; each element of a fixed-size array whose element type does,
// in a loop; the variant an enum's tag picks. It stops at every other
// reference and every pointer: the placement rules keep a traced reference
// from hiding behind them (regionTracedCheckAll).
static void genlTraceWalk(GenState *gen, LLVMValueRef valptr, INode *vtype) {
    INode *typedcl = itypeGetTypeDcl(vtype);
    switch (typedcl->tag) {
    case RefTag:
        // A virtual reference into a traced region is refused
        // (ErrorTracedRefKind), so a traced reference is a single one
        if (regionIsTraced(((RefNode *)typedcl)->region))
            genlTraceRef(gen, valptr, (RefNode *)typedcl);
        // Any other owning reference to a value holding one is passed through. A barrier's
        // walk passes through only an owner of an array body: the owner stored carries the
        // count, so every element is handed over (a store of the whole owner puts them all
        // where the collector cannot see). Any other owner holding a barriered reference is
        // refused (itypeCannotTrace), since a store of it could not be heard.
        else if (itypeHoldsTraced(typedcl)
            && (!genlTraceBarrier || (refIsFat((RefNode *)typedcl) && itypeIsArrayBody(((RefNode *)typedcl)->vtexp)))
            && (!refIsFat((RefNode *)typedcl) || itypeIsArrayBody(((RefNode *)typedcl)->vtexp)))
            genlTraceThrough(gen, valptr, (RefNode *)typedcl);
        return;
    case TTupleTag:
    {
        LLVMTypeRef tupllvm = genlType(gen, typedcl);
        INode **elemp;
        uint32_t cnt;
        unsigned index = 0;
        for (nodesFor(((TupleNode *)typedcl)->elems, cnt, elemp)) {
            if (genlTraceWants(*elemp))
                genlTraceWalk(gen, LLVMBuildStructGEP2(gen->builder, tupllvm, valptr, index, "tupelem"), *elemp);
            ++index;
        }
        return;
    }
    case ArrayTag:
    {
        INode *elemtype = arrayElemType(typedcl);
        if (!genlTraceWants(elemtype))
            return;
        LLVMValueRef count;
        LLVMValueRef first = genlArrayFirst(gen, valptr, typedcl, &count);
        genlEachElem(gen, first, count, elemtype, genlTraceElem, 0);
        return;
    }
    case StructTag:
    {
        StructNode *strnode = (StructNode *)typedcl;
        // A variant's layout, nullable pointer or not, is its enum's decision
        INode *enumnode = strnode->basetrait ? itypeGetTypeDcl(strnode->basetrait) : NULL;
        if (enumnode && enumnode->tag == StructTag && (enumnode->flags & EnumType))
            genlType(gen, enumnode);
        // An erased value is traced by its own record's trace
        if (coreIsErased((INode *)strnode)) {
            if (!genlTraceBarrier)
                genlTraceErased(gen, valptr, strnode);
            return;
        }
        if (strnode->derived)
            genlTraceVariants(gen, valptr, strnode);
        else if (strnode->flags & NullablePtr)
            genlTraceNullableVariant(gen, valptr, strnode);
        else
            genlTraceFields(gen, valptr, strnode);
        // The values a type declaring GcTraceElements holds where it points are
        // reached by its gcTraceElements
        INode *traceelem = structGcTraceElementsElem(strnode);
        // Array[T]'s are reached through a slice, which carries the count a thin
        // address lacks: whatever holds the slice traces them (a List, by its own
        // gcTraceElements); the body is never walked as a value
        if (traceelem && genlTraceWants(traceelem) && strnode->namesym != arrayTypeDcl->namesym)
            genlTraceElements(gen, valptr, strnode, traceelem);
        return;
    }
    default:
        return;
    }
}

// Hand each traced reference the value of type 'vtype' at 'valptr' holds to
// its region's 'mark', with 'mode' where 'mark' takes it: what 'mem.trace'
// expands to, and the body of a record's trace. Nothing, for a type holding
// no traced reference.
void genlTraceAt(GenState *gen, LLVMValueRef valptr, INode *vtype, LLVMValueRef mode) {
    if (!itypeHoldsTraced(vtype))
        return;
    LLVMValueRef svmode = genlTraceMode;
    int svbarrier = genlTraceBarrier;
    genlTraceMode = mode;
    genlTraceBarrier = 0;
    genlTraceWalk(gen, valptr, vtype);
    genlTraceMode = svmode;
    genlTraceBarrier = svbarrier;
}

// A value of type 'vtype' was just stored at 'valptr', memory that is not a
// local: hand each reference it holds into a traced region declaring
// 'writeBarrier' to that method, with the header of what it points at (the
// trace's walk, genlTraceWalk). Keyed on what was stored, never on where: a
// store through a borrow cannot know its container, and needs not. Nothing,
// for a type holding no such reference -- every type, in a program with no
// traced region.
void genlBarrierAt(GenState *gen, LLVMValueRef valptr, INode *vtype) {
    if (!itypeHoldsBarriered(vtype))
        return;
    int svbarrier = genlTraceBarrier;
    genlTraceBarrier = 1;
    genlTraceWalk(gen, valptr, vtype);
    genlTraceBarrier = svbarrier;
}

// A record's function for 'vtype' (its finalizer or its trace), of type
// 'fntype' and named 'name': 'body' generates what it does to the value at its
// first parameter. It is generated as a function of its own, so the
// generator's state for the function being generated is set aside around it,
// as genlFn does for a nested one.
typedef void (*GenlTypeRecBody)(GenState *gen, LLVMValueRef fn, INode *vtype);
static LLVMValueRef genlTypeRecFn(GenState *gen, INode *vtype, LLVMTypeRef fntype, char *name, GenlTypeRecBody body) {
    LLVMValueRef fn = LLVMAddFunction(gen->module, name, fntype);
    LLVMSetLinkage(fn, LLVMPrivateLinkage);

    LLVMValueRef svfn = gen->fn;
    LLVMBuilderRef svbuilder = gen->builder;
    LLVMValueRef svallocaPoint = gen->allocaPoint;
    INode *svfnblock = gen->fnblock;
    int svexitzero = gen->exitzero;
    GenRoots svroots;
    genlRootsSave(gen, &svroots);
    gen->fn = fn;
    gen->fnblock = NULL;
    gen->exitzero = 0;

    // A call it makes to an inlinable function needs a location in a debug
    // build, so the function has a subprogram, placed at the type
    INode *typedcl = itypeGetTypeDcl(vtype);
    if (gen->opt->debuginfo) {
        LLVMMetadataRef difile = genlDiFile(gen, typedcl);
        LLVMMetadataRef sptype = LLVMDIBuilderCreateSubroutineType(gen->dibuilder, difile, NULL, 0, 0);
        LLVMMetadataRef sp = LLVMDIBuilderCreateFunction(gen->dibuilder, difile,
            name, strlen(name), name, strlen(name), difile, typedcl->linenbr, sptype, 1, 1, typedcl->linenbr, 0, 0);
        LLVMSetSubprogram(fn, sp);
    }
    gen->builder = LLVMCreateBuilderInContext(gen->context);
    LLVMPositionBuilderAtEnd(gen->builder, LLVMAppendBasicBlockInContext(gen->context, fn, "entry"));
    if (gen->opt->debuginfo) {
        unsigned col = typedcl->srcp && typedcl->linep ? (unsigned)(typedcl->srcp - typedcl->linep) : 0;
        LLVMMetadataRef loc = LLVMDIBuilderCreateDebugLocation(gen->context, typedcl->linenbr, col, LLVMGetSubprogram(fn), NULL);
        LLVMSetCurrentDebugLocation2(gen->builder, loc);
    }
    gen->allocaPoint = LLVMBuildAlloca(gen->builder, LLVMInt32TypeInContext(gen->context), "alloca_point");

    body(gen, fn, vtype);
    LLVMBuildRet(gen->builder, LLVMGetUndef(LLVMGetReturnType(fntype)));
    // Rooted like any function, should what it expands hold a traced reference
    genlRootFrame(gen);

    if (LLVMGetInstructionParent(gen->allocaPoint))
        LLVMInstructionEraseFromParent(gen->allocaPoint);
    LLVMDisposeBuilder(gen->builder);
    gen->builder = svbuilder;
    gen->fn = svfn;
    gen->allocaPoint = svallocaPoint;
    gen->fnblock = svfnblock;
    gen->exitzero = svexitzero;
    genlRootsRestore(gen, &svroots);
    return fn;
}

// The finalizer's body: the value's death in place at the address it is
// handed, as 'mem.finalize' expands it (genlFinalizeAt): its 'final', its
// fields that need it, then the owners it holds
static void genlTypeRecFinalBody(GenState *gen, LLVMValueRef fn, INode *vtype) {
    genlFinalizeAt(gen, LLVMGetParam(fn, 0), vtype);
}

// The trace's body: each traced reference in the value at the address it is
// handed, given to its region's 'mark' with the mode it was called in, as
// 'mem.trace' expands it (genlTraceAt)
static void genlTypeRecTraceBody(GenState *gen, LLVMValueRef fn, INode *vtype) {
    genlTraceAt(gen, LLVMGetParam(fn, 0), vtype, LLVMGetParam(fn, 1));
}

// Whether core's TypeRecord is laid out as the compiler fills it: two usizes,
// two pointers to functions, and a u32; the finalizer's function taking a
// pointer, the trace's a pointer and a u32
static int genlTypeRecLayoutOk(GenState *gen, LLVMTypeRef rectype, LLVMTypeRef finaltype, LLVMTypeRef tracetype) {
    if (LLVMGetTypeKind(rectype) != LLVMStructTypeKind || LLVMCountStructElementTypes(rectype) != TypeRecFieldCount)
        return 0;
    LLVMTypeRef usize = genlType(gen, (INode*)usizeType);
    LLVMTypeRef u32 = LLVMInt32TypeInContext(gen->context);
    LLVMTypeRef traceparms[2];
    if (tracetype == NULL || LLVMCountParamTypes(tracetype) != 2)
        return 0;
    LLVMGetParamTypes(tracetype, traceparms);
    return LLVMStructGetTypeAtIndex(rectype, TypeRecSize) == usize
        && LLVMStructGetTypeAtIndex(rectype, TypeRecAlign) == usize
        && LLVMGetTypeKind(LLVMStructGetTypeAtIndex(rectype, TypeRecFinalize)) == LLVMPointerTypeKind
        && LLVMGetTypeKind(LLVMStructGetTypeAtIndex(rectype, TypeRecTrace)) == LLVMPointerTypeKind
        && LLVMStructGetTypeAtIndex(rectype, TypeRecFlags) == u32
        && finaltype != NULL && LLVMCountParamTypes(finaltype) == 1
        && LLVMGetTypeKind(traceparms[0]) == LLVMPointerTypeKind && traceparms[1] == u32;
}

// The function type a record's finalize or trace slot points at: 'fn(p *u8)',
// or 'fn(p: *u8, mode: u32)', read from core's declaration of the slot, so a
// call through it is typed as the slot is
static LLVMTypeRef genlTypeRecSlotFnType(GenState *gen, StructNode *recnode, unsigned index) {
    if (recnode->fields.used != TypeRecFieldCount)
        return NULL;
    INode *slottype = itypeGetTypeDcl(((FieldDclNode *)nodelistGet(&recnode->fields, index))->vtype);
    if (slottype->tag != RefTag)
        return NULL;
    INode *fnsig = itypeGetTypeDcl(((RefNode *)slottype)->vtexp);
    return fnsig->tag == FnSigTag ? genlType(gen, fnsig) : NULL;
}

// The type record of 'vtype': a private constant of core's TypeRecord, what a
// region's 'alloc(size usize, ty *TypeRecord)' is handed and what
// 'mem.typeRecord[T]()' is the address of. Its size and alignment are the
// target's (as mem.sizeof and mem.alignof, but a variant's alignment is its
// enum's: genlAllocAlign); its finalizer is the value's death
// in place (genlTypeRecFinalBody), or the shared do-nothing function where
// finalizing does nothing, which its flags say too; its trace hands each
// traced reference the value holds to its region's 'mark' (genlTypeRecTraceBody),
// or is the shared do-nothing trace where it holds none, which its flags say
// too. Built once per type in
// each object, so two objects hold two records of one type: nothing compares
// records by address. 'recptrtype' is the '*TypeRecord' the caller declared,
// which names the struct to build.
LLVMValueRef genlTypeRecord(GenState *gen, INode *vtype, INode *recptrtype) {
    return genlTypeRecordOf(gen, vtype, (StructNode *)itypeGetTypeDcl(((StarNode *)itypeGetTypeDcl(recptrtype))->vtexp));
}

// The same, handed core's TypeRecord struct itself: a root map's records,
// which no declaration names (genlRootFrame)
LLVMValueRef genlTypeRecordOf(GenState *gen, INode *vtype, StructNode *recnode) {
    for (uint32_t i = 0; i < gen->tyreccnt; ++i) {
        if (itypeIsSame(gen->tyrectypes[i], vtype))
            return gen->tyrecs[i];
    }

    LLVMTypeRef rectype = genlType(gen, (INode*)recnode);
    LLVMTypeRef finaltype = genlTypeRecSlotFnType(gen, recnode, TypeRecFinalize);
    LLVMTypeRef tracetype = genlTypeRecSlotFnType(gen, recnode, TypeRecTrace);
    if (!genlTypeRecLayoutOk(gen, rectype, finaltype, tracetype))
        errorExit(ExitGen, "Internal error: core's TypeRecord is not laid out as the compiler fills it: "
            "'size: usize; align: usize; finalize: &fn(p: *u8); trace: &fn(p: *u8, mode: u32); flags: u32;'");

    // The record is remembered before its finalizer and trace are generated,
    // which may ask for records of their own, this one among them
    uint32_t index = gen->tyreccnt;
    char name[64];
    sprintf(name, "cone.tyrec.%u", index);
    LLVMValueRef record = LLVMAddGlobal(gen->module, rectype, name);
    LLVMSetGlobalConstant(record, 1);
    LLVMSetLinkage(record, LLVMPrivateLinkage);
    if (index == gen->tyrecmax) {
        uint32_t newmax = gen->tyrecmax ? gen->tyrecmax * 2 : 16;
        INode **types = (INode **)memAllocBlk(newmax * sizeof(INode *));
        LLVMValueRef *recs = (LLVMValueRef *)memAllocBlk(newmax * sizeof(LLVMValueRef));
        if (index) {
            memcpy(types, gen->tyrectypes, index * sizeof(INode *));
            memcpy(recs, gen->tyrecs, index * sizeof(LLVMValueRef));
        }
        gen->tyrectypes = types;
        gen->tyrecs = recs;
        gen->tyrecmax = newmax;
    }
    gen->tyrectypes[index] = vtype;
    gen->tyrecs[index] = record;
    gen->tyreccnt = index + 1;

    int needsfinal = itypeNeedsFinal(vtype);
    int traced = itypeHoldsTraced(vtype);
    LLVMTypeRef valtype = genlType(gen, vtype);
    LLVMTypeRef usize = genlType(gen, (INode*)usizeType);
    LLVMValueRef fields[TypeRecFieldCount];
    fields[TypeRecSize] = LLVMConstInt(usize, LLVMABISizeOfType(gen->datalayout, valtype), 0);
    fields[TypeRecAlign] = LLVMConstInt(usize, genlAllocAlign(gen, vtype), 0);
    if (needsfinal) {
        sprintf(name, "cone.tyrec.final.%u", index);
        fields[TypeRecFinalize] = genlTypeRecFn(gen, vtype, finaltype, name, genlTypeRecFinalBody);
    }
    else
        fields[TypeRecFinalize] = genlTypeRecNothing(gen, finaltype, &gen->tyrecnothing, "cone.tyrec.nothing");
    if (traced) {
        sprintf(name, "cone.tyrec.trace.%u", index);
        fields[TypeRecTrace] = genlTypeRecFn(gen, vtype, tracetype, name, genlTypeRecTraceBody);
    }
    else
        fields[TypeRecTrace] = genlTypeRecNothing(gen, tracetype, &gen->tyrecuntraced, "cone.tyrec.untraced");
    fields[TypeRecFlags] = LLVMConstInt(LLVMInt32TypeInContext(gen->context),
        (needsfinal ? TypeRecFlagFinal : 0) | (traced ? TypeRecFlagTraced : 0), 0);
    LLVMSetInitializer(record, LLVMConstNamedStruct(rectype, fields, TypeRecFieldCount));
    return record;
}

static void genlAliasElem(GenState *gen, LLVMValueRef elemptr, INode *elemtype, long long amount) {
    genlAliasHeld(gen, elemptr, elemtype, amount);
}

// A value at 'valptr' was copied: each counted reference its death releases
// gains 'amount' holders (flowHeldCounted). The mirror of that death: a counted
// reference itself, each element of a tuple or an array, each field of a
// struct, and in an enum, each field of the variant the tag picks.
void genlAliasHeld(GenState *gen, LLVMValueRef valptr, INode *type, long long amount) {
    INode *typedcl = itypeGetTypeDcl(type);
    INode **nodesp;
    uint32_t cnt;
    switch (typedcl->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        if (flowIsRcRef(typedcl))
            genlRegionAlias(gen, LLVMBuildLoad2(gen->builder, genlType(gen, typedcl), valptr, "heldref"), amount, (RefNode *)typedcl);
        return;
    case TTupleTag:
    {
        LLVMTypeRef tupllvm = genlType(gen, typedcl);
        unsigned index = 0;
        for (nodesFor(((TupleNode *)typedcl)->elems, cnt, nodesp)) {
            if (flowIsRcRef(*nodesp) || flowHeldCounted(*nodesp))
                genlAliasHeld(gen, LLVMBuildStructGEP2(gen->builder, tupllvm, valptr, index, ""), *nodesp, amount);
            ++index;
        }
        return;
    }
    case ArrayTag:
    {
        INode *elemtype = arrayElemType(typedcl);
        if (!flowIsRcRef(elemtype) && !flowHeldCounted(elemtype))
            return;
        LLVMValueRef count;
        LLVMValueRef first = genlArrayFirst(gen, valptr, typedcl, &count);
        genlEachElem(gen, first, count, elemtype, genlAliasElem, amount);
        return;
    }
    case StructTag:
        break;
    default:
        return;
    }
    StructNode *strnode = (StructNode *)typedcl;
    LLVMTypeRef strtype = genlType(gen, (INode*)strnode);
    if (!(strnode->flags & EnumType)) {
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            FieldDclNode *field = (FieldDclNode *)*nodesp;
            if (flowIsRcRef(field->vtype) || flowHeldCounted(field->vtype))
                genlAliasHeld(gen, LLVMBuildStructGEP2(gen->builder, strtype, valptr, field->index, ""), field->vtype, amount);
        }
        return;
    }

    LLVMBasicBlockRef doneblk = genlInsertBlock(gen, "aliasheld");
    if (strnode->flags & NullablePtr) {
        // The one variant with a field is the reference; null is the empty one
        for (nodesFor(strnode->derived, cnt, nodesp)) {
            StructNode *variant = (StructNode *)*nodesp;
            if (variant->fields.used != 2 || !flowVariantHeldCounted((INode*)variant))
                continue;
            RefNode *reftype = (RefNode *)itypeGetTypeDcl(((FieldDclNode *)nodelistGet(&variant->fields, 1))->vtype);
            LLVMValueRef ref = LLVMBuildLoad2(gen->builder, strtype, valptr, "nullable");
            // A fat reference is null by its pointer, its first word
            LLVMValueRef refptr = LLVMGetTypeKind(strtype) == LLVMPointerTypeKind
                ? ref : LLVMBuildExtractValue(gen->builder, ref, 0, "nullableptr");
            LLVMBasicBlockRef someblk = genlInsertBlock(gen, "aliassome");
            LLVMBuildCondBr(gen->builder, LLVMBuildIsNotNull(gen->builder, refptr, "present"), someblk, doneblk);
            LLVMPositionBuilderAtEnd(gen->builder, someblk);
            genlRegionAlias(gen, ref, amount, reftype);
        }
        LLVMBuildBr(gen->builder, doneblk);
        LLVMPositionBuilderAtEnd(gen->builder, doneblk);
        return;
    }

    FieldDclNode *tagfld = NULL;
    for (nodelistFor(&strnode->fields, cnt, nodesp)) {
        if ((*nodesp)->flags & IsTagField)
            tagfld = (FieldDclNode*)*nodesp;
    }
    LLVMTypeRef tagtype = genlType(gen, tagfld->vtype);
    LLVMValueRef tagptr = LLVMBuildStructGEP2(gen->builder, strtype, valptr, tagfld->index, "tagref");
    LLVMValueRef dispatch = LLVMBuildSwitch(gen->builder, LLVMBuildLoad2(gen->builder, tagtype, tagptr, "tag"),
        doneblk, strnode->derived->used);
    for (nodesFor(strnode->derived, cnt, nodesp)) {
        StructNode *variant = (StructNode *)*nodesp;
        if (!flowVariantHeldCounted((INode*)variant))
            continue;
        LLVMBasicBlockRef caseblk = genlInsertBlock(gen, "aliasvariant");
        LLVMAddCase(dispatch, genlTagConst(tagtype, variant), caseblk);
        LLVMPositionBuilderAtEnd(gen->builder, caseblk);
        LLVMTypeRef vartype = genlType(gen, (INode*)variant);
        LLVMValueRef varptr = LLVMBuildBitCast(gen->builder, valptr, LLVMPointerType(vartype, 0), "variant");
        INode **fldp;
        uint32_t fldcnt;
        for (nodelistFor(&variant->fields, fldcnt, fldp)) {
            FieldDclNode *field = (FieldDclNode *)*fldp;
            LLVMValueRef fldptr;
            if (flowIsRcRef(field->vtype) || flowHeldCounted(field->vtype)) {
                fldptr = LLVMBuildStructGEP2(gen->builder, vartype, varptr, field->index, "");
                genlAliasHeld(gen, fldptr, field->vtype, amount);
            }
        }
        LLVMBuildBr(gen->builder, doneblk);
    }
    LLVMPositionBuilderAtEnd(gen->builder, doneblk);
}

// The body of an enum's drop (structSetEnumDropFn): the value 'self' points at
// dies as the variant it holds would, finalized in place (genlFinalizeAt): the
// variant's drop -- its own 'final', the enum's 'final', each finalizing field's
// death, then the owning references its fields hold, the common fields' among
// them. The tag picks the variant, and a variant with nothing to do has no case.
// The nullable-pointer layout has no tag: the value is the one variant's
// reference, and null is the empty variant, which has nothing to do.
static void genlEnumDrop(GenState *gen, FnDclNode *fnnode) {
    StructNode *enumnode = (StructNode*)fnnode->dclinfo.owner;
    LLVMValueRef selfptr = LLVMGetParam(gen->fn, 0);
    LLVMTypeRef enumtype = genlType(gen, (INode*)enumnode);
    LLVMBasicBlockRef doneblk = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "dropdone");
    INode **nodesp;
    uint32_t cnt;

    if (enumnode->flags & NullablePtr) {
        StructNode *somenode = NULL;
        for (nodesFor(enumnode->derived, cnt, nodesp)) {
            if (((StructNode*)*nodesp)->fields.used == 2)
                somenode = (StructNode*)*nodesp;
        }
        LLVMValueRef ptr = LLVMBuildLoad2(gen->builder, enumtype, selfptr, "nullable");
        if (LLVMGetTypeKind(enumtype) != LLVMPointerTypeKind)
            ptr = LLVMBuildExtractValue(gen->builder, ptr, 0, "ptr");   // a fat pointer's
        LLVMValueRef present = LLVMBuildIsNotNull(gen->builder, ptr, "present");
        LLVMBasicBlockRef someblk = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "dropsome");
        LLVMBuildCondBr(gen->builder, present, someblk, doneblk);
        LLVMPositionBuilderAtEnd(gen->builder, someblk);
        genlFinalizeAt(gen, selfptr, (INode*)somenode);
        LLVMBuildBr(gen->builder, doneblk);
    }
    else {
        FieldDclNode *tagfld = NULL;
        for (nodelistFor(&enumnode->fields, cnt, nodesp)) {
            if ((*nodesp)->flags & IsTagField)
                tagfld = (FieldDclNode*)*nodesp;
        }
        LLVMTypeRef tagtype = genlType(gen, tagfld->vtype);
        LLVMValueRef tagptr = LLVMBuildStructGEP2(gen->builder, enumtype, selfptr, tagfld->index, "tagref");
        LLVMValueRef tag = LLVMBuildLoad2(gen->builder, tagtype, tagptr, "tag");
        LLVMValueRef dispatch = LLVMBuildSwitch(gen->builder, tag, doneblk, enumnode->derived->used);
        for (nodesFor(enumnode->derived, cnt, nodesp)) {
            StructNode *variant = (StructNode*)*nodesp;
            if (!itypeNeedsFinal((INode*)variant))
                continue;
            LLVMBasicBlockRef caseblk = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "dropvariant");
            LLVMAddCase(dispatch, genlTagConst(tagtype, variant), caseblk);
            LLVMPositionBuilderAtEnd(gen->builder, caseblk);
            LLVMValueRef varptr = LLVMBuildBitCast(gen->builder, selfptr,
                LLVMPointerType(genlType(gen, (INode*)variant), 0), "variant");
            genlFinalizeAt(gen, varptr, (INode*)variant);
            LLVMBuildBr(gen->builder, doneblk);
        }
    }
    LLVMPositionBuilderAtEnd(gen->builder, doneblk);
}

// The region's header for the value an owning reference points at: the
// allocation's first field, which is where 'alloc' returned. It sits before
// the value by the offset of the value in the {region, permission, value}
// layout, so the address is computed from that layout rather than assuming any
// region's or permission's size. This is the 'self' every region method but
// 'alloc' and 'init' is handed.
static LLVMValueRef genlRegionHeader(GenState *gen, LLVMValueRef valptr, RefNode *refnode) {
    genlRefTypeSetup(gen, refnode);
    unsigned long long offset = LLVMOffsetOfElement(gen->datalayout, refnode->typeinfo->structype, ValueField);
    LLVMTypeRef hdrptrtype = LLVMPointerType(genlType(gen, refnode->region), 0);
    if (offset == 0)
        return LLVMBuildBitCast(gen->builder, valptr, hdrptrtype, "header");
    LLVMTypeRef bytetype = LLVMInt8TypeInContext(gen->context);
    LLVMValueRef bytep = LLVMBuildBitCast(gen->builder, valptr, LLVMPointerType(bytetype, 0), "");
    LLVMValueRef back = LLVMConstInt(genlType(gen, (INode*)usizeType), -(long long)offset, 1);
    bytep = LLVMBuildGEP2(gen->builder, bytetype, bytep, &back, 1, "");
    return LLVMBuildBitCast(gen->builder, bytep, hdrptrtype, "header");
}

// The type record of the value an owning virtual reference points at: its
// vtable's last slot, after the methods and field offsets (genlVtable). Its
// concrete type is erased, so its finalizer and its alignment are read from
// here rather than known.
static LLVMValueRef genlVirtRecord(GenState *gen, LLVMValueRef ref, RefNode *refnode) {
    genlType(gen, (INode*)refnode);    // Make sure the vtable is built
    if (typeRecordStruct() == NULL)
        errorExit(ExitGen, "Internal error: an owning virtual reference is released, and core declares no 'mem.typeRecord' whose TypeRecord its vtable could hold");
    Vtable *vtable = ((StructNode *)itypeGetTypeDcl(refnode->vtexp))->vtable;
    LLVMValueRef vtablep = LLVMBuildExtractValue(gen->builder, ref, 1, "vtable");
    LLVMValueRef recp = LLVMBuildStructGEP2(gen->builder, vtable->llvmvtable, vtablep, vtable->methfld->used, "typerecordp");
    return LLVMBuildLoad2(gen->builder, LLVMPointerTypeInContext(gen->context, 0), recp, "typerecord");
}

// The region's header for the value an owning virtual reference points at.
// The allocation is laid out {region, permission, value} for the concrete
// type, so the value sits at the region and permission's size rounded up to
// its own alignment. The first part is the reference type's; the alignment is
// the concrete type's, read from its record at run time, and only where the
// header is not empty (a 'Uni' allocation's value is its start).
static LLVMValueRef genlVirtHeader(GenState *gen, LLVMValueRef ref, LLVMValueRef valptr, RefNode *refnode) {
    LLVMTypeRef hdrtypes[2];
    hdrtypes[0] = genlType(gen, refnode->region);
    hdrtypes[1] = genlType(gen, refnode->perm);
    LLVMTypeRef hdrtype = LLVMStructTypeInContext(gen->context, hdrtypes, 2, 0);
    unsigned long long prefix = LLVMOffsetOfElement(gen->datalayout, hdrtype, 1)
        + LLVMABISizeOfType(gen->datalayout, hdrtypes[1]);
    if (prefix == 0)
        return valptr;
    LLVMTypeRef usize = genlType(gen, (INode*)usizeType);
    StructNode *recnode = typeRecordStruct();
    LLVMValueRef rec = genlVirtRecord(gen, ref, refnode);
    LLVMValueRef alignp = LLVMBuildStructGEP2(gen->builder, genlType(gen, (INode*)recnode), rec, TypeRecAlign, "alignp");
    LLVMValueRef align = LLVMBuildLoad2(gen->builder, usize, alignp, "align");
    // (prefix + align - 1) & -align: the prefix rounded up to the alignment
    LLVMValueRef mask = LLVMBuildNeg(gen->builder, align, "alignmask");
    LLVMValueRef up = LLVMBuildAdd(gen->builder, LLVMConstInt(usize, prefix, 0),
        LLVMBuildSub(gen->builder, align, LLVMConstInt(usize, 1, 0), ""), "");
    LLVMValueRef offset = LLVMBuildAnd(gen->builder, up, mask, "hdroffset");
    LLVMValueRef back = LLVMBuildNeg(gen->builder, offset, "");
    LLVMTypeRef bytetype = LLVMInt8TypeInContext(gen->context);
    return LLVMBuildGEP2(gen->builder, bytetype, valptr, &back, 1, "header");
}

// The header of what an owning reference 'ref' points at ('valptr'), of any kind
static LLVMValueRef genlOwnerHeader(GenState *gen, LLVMValueRef ref, LLVMValueRef valptr, RefNode *refnode) {
    if (refnode->tag == VirtRefTag)
        return genlVirtHeader(gen, ref, valptr, refnode);
    return genlRegionHeader(gen, valptr, refnode);
}

// The value an owning virtual reference points at dies in place: its concrete
// type's finalizer, called through its record (the value's death, less any
// free, as genlFinalizeAt would generate it had the type been known)
static void genlVirtFinalize(GenState *gen, LLVMValueRef ref, LLVMValueRef valptr, RefNode *refnode) {
    StructNode *recnode = typeRecordStruct();
    LLVMValueRef rec = genlVirtRecord(gen, ref, refnode);
    LLVMValueRef finalp = LLVMBuildStructGEP2(gen->builder, genlType(gen, (INode*)recnode), rec, TypeRecFinalize, "finalizep");
    LLVMValueRef final = LLVMBuildLoad2(gen->builder, LLVMPointerTypeInContext(gen->context, 0), finalp, "finalize");
    LLVMBuildCall2(gen->builder, genlTypeRecSlotFnType(gen, recnode, TypeRecFinalize), final, &valptr, 1, "");
}

// Call a region method that takes the header as 'self'
static LLVMValueRef genlRegionCall(GenState *gen, FnDclNode *meth, LLVMValueRef header) {
    return genlFnCallInternal(gen, SimpleDispatch, (INode*)meth, 1, &header, NULL);
}

// A lock-managed allocation keeps its lock in the header, after the region's
// part ({region, lock, value}). A guard's permission says which of the lock's
// locks it holds (permHeld), and the lock's method taking or giving back that
// one is called with the lock's address: 'acquireMut' or 'acquireRead' as the
// guard is made, 'releaseMut' or 'releaseRead' as it goes. An acquiring
// method that also takes a file and a line is handed where the borrow is
// ('site'), for a lock that refuses a borrow by a panic to name it.
static void genlLockCall(GenState *gen, LLVMValueRef ref, RefNode *guardtype, int acquire, INode *site) {
    PermNode *held = (PermNode *)itypeGetTypeDcl(guardtype->perm);
    Name *name = held->held == LockHeldMut
        ? (acquire ? acquireMutMethodName : releaseMutMethodName)
        : (acquire ? acquireReadMethodName : releaseReadMethodName);
    INode *meth = iNsTypeFindFnField((INsTypeNode *)held->lock, name);
    if (meth == NULL || meth->tag != FnDclTag)
        errorExit(ExitGen, "Internal error: lock permission %s has no %s, which lockPermCheck requires",
            &held->lock->namesym->namestr, &name->namestr);
    genlRefTypeSetup(gen, guardtype);
    LLVMValueRef header = genlRegionHeader(gen, ref, guardtype);
    LLVMValueRef args[3];
    uint32_t nargs = 1;
    args[0] = LLVMBuildStructGEP2(gen->builder, guardtype->typeinfo->structype, header, PermField, "lock");
    FnSigNode *sig = (FnSigNode *)itypeGetTypeDcl(((FnDclNode *)meth)->vtype);
    if (acquire && site && sig->parms->used == 3) {
        size_t len;
        char *file = genlSrcFileName(site, &len);
        args[nargs++] = genlSrcFileSlice(gen, file, len);
        args[nargs++] = LLVMConstInt(LLVMInt32TypeInContext(gen->context), site->linenbr, 0);
    }
    genlFnCallInternal(gen, SimpleDispatch, meth, nargs, args, NULL);
}

LLVMValueRef genlLockAcquire(GenState *gen, LLVMValueRef ref, RefNode *guardtype, INode *site) {
    genlLockCall(gen, ref, guardtype, 1, site);
    return ref;
}

// The guard of a counted copy ('count': flow's counting of the operand), made
// with both checks run before either store: the count's overflow check, then the
// lock's own, then the lock's word and the count are stored. A panic from
// either check sees neither changed, and between its stores and the restoring
// ones the guard's death makes there is no call, so LLVM may delete both pairs.
// Whether the count was raised is the guard's death to say, so the order holds
// only where a wait, or any other code, cannot run between the two: the region
// is core's 'Rc', whose count is not atomic, and the lock is core's 'Rwcell',
// whose acquire only tests and sets its own word. A lock a program writes, or
// one that waits (Mutex, Rwlock), may run code that drops the owner while the
// count is not yet held, so those take the count first (genlLockAcquire).
// Returns NULL when this does not apply.
LLVMValueRef genlLockGuard(GenState *gen, INode *operand, RefNode *guardtype, INode *site) {
    if (operand->tag != RefCountTag || ((RefCountNode *)operand)->amt != 1 || guardtype->tag != RefTag)
        return NULL;
    RefCountNode *count = (RefCountNode *)operand;
    RefNode *reftype = (RefNode *)iexpGetTypeDcl(operand);
    INode *perm = itypeGetTypeDcl(guardtype->perm);
    if (reftype->tag != RefTag || perm->tag != PermTag || !eachIsCore(itypeGetTypeDcl(guardtype->region), "Rc", 2)
        || !eachIsCore(((PermNode *)perm)->lock, "Rwcell", 6))
        return NULL;
    FnDclNode *checkmeth = regionMethod(guardtype->region, aliasCheckMethodName);
    if (checkmeth == NULL)
        return NULL;
    LLVMValueRef ref = genlExpr(gen, count->exp);
    genlRefTypeSetup(gen, guardtype);
    LLVMValueRef header = genlOwnerHeader(gen, ref, genlRefPtr(gen, ref, reftype), reftype);
    LLVMValueRef owners = genlRegionCall(gen, checkmeth, header);
    LLVMValueRef held = LLVMBuildICmp(gen->builder, LLVMIntNE, owners, LLVMConstInt(LLVMTypeOf(owners), 0, 0), "held");
    unsigned id = LLVMLookupIntrinsicID("llvm.assume", strlen("llvm.assume"));
    LLVMValueRef assumefn = LLVMGetIntrinsicDeclaration(gen->module, id, NULL, 0);
    LLVMBuildCall2(gen->builder, LLVMIntrinsicGetType(gen->context, id, NULL, 0), assumefn, &held, 1, "");
    genlLockCall(gen, ref, guardtype, 1, site);
    genlRegionAlias(gen, ref, 1, reftype);
    return ref;
}

// A path from a value inwards to a part of it that was moved out: each step is
// the node that took it -- an element index or a dereference, never a field
// access -- outermost last, so steps[0] is the first step inside the value.
typedef struct {
    INode **steps;
    int len;
    LLVMValueRef active;    // NULL if it surely happened; else an i1, whether it did (VarPartFlag)
} MovedPath;

static void genlHollowDeath(GenState *gen, LLVMValueRef valptr, RefNode *refnode, MovedPath *paths, int npaths, int depth);

// The value an owning reference points at is dead: finalize it in place, as a
// value on the stack is (genlFinalizeAt: its 'final', its fields that need
// it, the owners it holds), then give the memory back through the region's
// 'free', where it has one. With 'paths', the value or a part of it was moved
// out, and it dies hollow (genlHollowDeath) instead.
static void genlRegionDeath(GenState *gen, LLVMValueRef ref, LLVMValueRef valptr, RefNode *refnode, MovedPath *paths, int npaths, int depth) {
    if (paths) {
        genlHollowDeath(gen, valptr, refnode, paths, npaths, depth);
        return;
    }
    if (refnode->tag == VirtRefTag)
        genlVirtFinalize(gen, ref, valptr, refnode);
    else if (refIsFat(refnode)) {
        // Each element dies in place, as a fixed array's do, the count being
        // the reference's second word
        INode *elemtype = itypeLenBodyElem(refnode->vtexp);
        if (itypeNeedsFinal(elemtype))
            genlEachElem(gen, valptr, LLVMBuildExtractValue(gen->builder, ref, 1, "count"), elemtype, genlFinalizeElem, 0);
    }
    else
        genlFinalizeAt(gen, valptr, refnode->vtexp);
    FnDclNode *freemeth = regionMethod(refnode->region, freeMethodName);
    if (freemeth)
        genlRegionCall(gen, freemeth, genlOwnerHeader(gen, ref, valptr, refnode));
}

// The fast path of a counted reference's release. In a release build the
// decrement stays in line at every release (the region's 'dealiasRef'), and the
// rest -- the value's finalizing and the region's 'free' -- is one cold function
// for each type and region, called only when the count reaches zero. So a drop
// of a type that holds such a reference is a few instructions however large the
// pointee's own drop is, and small enough for LLVM to inline even where its
// instance is shared. Only a plain thin reference whole: a fat or virtual one,
// a guard, and a release of a value moved out of in part, keep the death in line.
static int genlDropSlowApplies(GenState *gen, RefNode *refnode, MovedPath *paths) {
    return gen->opt->release && !gen->opt->gpu && paths == NULL && refnode->tag == RefTag
        && !refIsFat(refnode) && !permHeldKind(refnode->perm);
}

static LLVMValueRef genlDropSlow(GenState *gen, RefNode *refnode) {
    for (GenDropSlow *known = gen->dropslow; known; known = known->next) {
        if (known->region == refnode->region && itypeIsSame(known->vtexp, refnode->vtexp))
            return known->fn;
    }
    LLVMTypeRef ptrtype = LLVMPointerTypeInContext(gen->context, 0);
    LLVMTypeRef fntype = LLVMFunctionType(LLVMVoidTypeInContext(gen->context), &ptrtype, 1, 0);
    char symbol[64];
    snprintf(symbol, sizeof(symbol), "cone.dropslow.%u", gen->dropslowcnt++);
    LLVMValueRef fn = LLVMAddFunction(gen->module, symbol, fntype);
    genlLinkage(fn, NULL, GenlDefined);
    genlComdat(gen, fn);
    genlFnAttr(gen, fn, "noinline");
    genlFnAttr(gen, fn, "cold");
    GenDropSlow *made = memAllocBlk(sizeof(GenDropSlow));
    made->vtexp = refnode->vtexp;
    made->region = refnode->region;
    made->fn = fn;
    made->next = gen->dropslow;
    gen->dropslow = made;

    // Generated as a function of its own, set aside from the one being built
    LLVMValueRef svfn = gen->fn;
    LLVMBuilderRef svbuilder = gen->builder;
    LLVMValueRef svallocaPoint = gen->allocaPoint;
    uint32_t svtempbase = gen->tempbase;
    gen->tempbase = gen->tempcnt;
    gen->fn = fn;
    gen->builder = LLVMCreateBuilderInContext(gen->context);
    LLVMPositionBuilderAtEnd(gen->builder, LLVMAppendBasicBlockInContext(gen->context, fn, "entry"));
    // The terms of the death it generates are placed in a subprogram (genlTerm),
    // so it has one, at the reference
    if (gen->opt->debuginfo) {
        INode *typedcl = (INode*)refnode;
        LLVMMetadataRef difile = genlDiFile(gen, typedcl);
        LLVMMetadataRef sptype = LLVMDIBuilderCreateSubroutineType(gen->dibuilder, difile, NULL, 0, 0);
        LLVMMetadataRef sp = LLVMDIBuilderCreateFunction(gen->dibuilder, difile,
            symbol, strlen(symbol), symbol, strlen(symbol), difile, typedcl->linenbr, sptype, 1, 1,
            typedcl->linenbr, LLVMDIFlagPrivate, 0);
        LLVMSetSubprogram(fn, sp);
        LLVMSetCurrentDebugLocation2(gen->builder,
            LLVMDIBuilderCreateDebugLocation(gen->context, typedcl->linenbr, 0, sp, NULL));
    }
    LLVMValueRef allocaPoint = LLVMBuildAlloca(gen->builder, LLVMInt32TypeInContext(gen->context), "alloca_point");
    gen->allocaPoint = allocaPoint;
    LLVMValueRef ref = LLVMGetParam(fn, 0);
    genlRegionDeath(gen, ref, ref, refnode, NULL, 0, 0);
    LLVMBuildRetVoid(gen->builder);
    if (LLVMGetInstructionParent(allocaPoint))
        LLVMInstructionEraseFromParent(allocaPoint);
    LLVMDisposeBuilder(gen->builder);
    gen->builder = svbuilder;
    gen->fn = svfn;
    gen->allocaPoint = svallocaPoint;
    gen->tempcnt = gen->tempbase;
    gen->tempbase = svtempbase;
    return fn;
}

// One owner of an owning reference goes away. A region with 'dealiasRef' is asked
// whether it was the last, and the value dies only if so. Without one, a 'Move'
// region's owner is the only one, and its going is the value's death; any
// other region's owner going is nothing at all [Jon 26 Sep]: such a value never
// dies by an owner, and is left to the region, in its own loop, or to nothing,
// to free. 'paths' (NULL for a whole value) are the parts moved out of what it
// points at, starting at 'depth'.
static void genlRegionDealiasPart(GenState *gen, LLVMValueRef ref, RefNode *refnode, MovedPath *paths, int npaths, int depth) {
    // A guard gives its lock back before it goes, while its owner still keeps
    // the header alive
    if (permHeldKind(refnode->perm))
        genlLockCall(gen, ref, refnode, 0, NULL);
    if (!regionReleaseActs(refnode->region))
        return;
    FnDclNode *dealiasmeth = regionMethod(refnode->region, dealiasRefMethodName);
    LLVMValueRef valptr = genlRefPtr(gen, ref, refnode);
    if (dealiasmeth == NULL) {
        genlRegionDeath(gen, ref, valptr, refnode, paths, npaths, depth);
        return;
    }
    LLVMValueRef last = genlRegionCall(gen, dealiasmeth, genlOwnerHeader(gen, ref, valptr, refnode));
    LLVMBasicBlockRef nofree = genlInsertBlock(gen, "nofree");
    LLVMBasicBlockRef dofree = genlInsertBlock(gen, "free");
    LLVMBuildCondBr(gen->builder, last, dofree, nofree);
    LLVMPositionBuilderAtEnd(gen->builder, dofree);
    if (genlDropSlowApplies(gen, refnode, paths))
        LLVMBuildCall2(gen->builder, LLVMGlobalGetValueType(genlDropSlow(gen, refnode)), genlDropSlow(gen, refnode), &ref, 1, "");
    else
        genlRegionDeath(gen, ref, valptr, refnode, paths, npaths, depth);
    LLVMBuildBr(gen->builder, nofree);
    LLVMPositionBuilderAtEnd(gen->builder, nofree);
}

static void genlRegionDealias(GenState *gen, LLVMValueRef ref, RefNode *refnode) {
    genlRegionDealiasPart(gen, ref, refnode, NULL, 0, 0);
}

// Release a value in memory at 'ptr' of type 'type', out of which something
// was moved ('paths', from 'depth' on). A path that ends here says the whole
// value moved: nothing is left to release. Nothing moves out of a field
// (flowRefuseMoveField), so a path runs on past a value only through an owning
// reference -- '**b' took what a referent's own owning reference points at --
// and that reference dies hollow in turn. Anything else a path runs through --
// an array element -- is not finalized at all: which elements are left is not
// tracked, so the ones that did not move leak rather than one being
// finalized twice.
static void genlReleasePart(GenState *gen, LLVMValueRef ptr, INode *type, MovedPath *paths, int npaths, int depth) {
    for (int i = 0; i < npaths; ++i) {
        if (paths[i].len <= depth)
            return;
    }
    INode *typedcl = itypeGetTypeDcl(type);
    if (typedcl->tag == RefTag) {
        RefNode *reftype = (RefNode *)typedcl;
        if (!regionIsOwning(reftype->region))
            return;
        genlRegionDealiasPart(gen, LLVMBuildLoad2(gen->builder, genlType(gen, typedcl), ptr, "partref"), reftype, paths, npaths, depth);
    }
}

// The value an owning reference points at dies with it, or a part of it, moved
// out: no finalizer runs for it, what is left is released (genlReleasePart),
// and the memory goes back through the region's 'free'. A path of one step
// moved the whole value out, leaving only the memory.
static void genlHollowDeath(GenState *gen, LLVMValueRef valptr, RefNode *refnode, MovedPath *paths, int npaths, int depth) {
    if (refnode->tag == RefTag)
        genlReleasePart(gen, valptr, refnode->vtexp, paths, npaths, depth + 1);
    FnDclNode *freemeth = regionMethod(refnode->region, freeMethodName);
    if (freemeth)
        genlRegionCall(gen, freemeth, genlRegionHeader(gen, valptr, refnode));
}

// The steps from a variable out to what a hollowing move took, found by
// walking the move's chain inwards to the variable (flowHollowOwner's walk),
// or to the temporary 'root' it was moved out through
static MovedPath genlMovedPath(INode *moved, INode *root) {
    MovedPath path;
    path.active = NULL;
    int len = 0;
    for (INode *exp = moved; exp != root && !(isNameUseNode(exp) && isExpNode(exp)); ) {
        switch (exp->tag) {
        case ArrIndexTag:
            ++len; exp = ((FnCallNode *)exp)->objfn; break;
        case DerefTag:
            ++len; exp = ((StarNode *)exp)->vtexp; break;
        case CastTag:
            exp = ((CastNode *)exp)->exp; break;
        default:
            errorUnreachable(moved, "a hollowing move whose chain does not reach its variable");
            path.steps = NULL; path.len = 0;
            return path;
        }
    }
    path.steps = (INode **)memAllocBlk(len * sizeof(INode *));
    path.len = len;
    int pos = len;
    for (INode *exp = moved; exp != root && !(isNameUseNode(exp) && isExpNode(exp)); ) {
        switch (exp->tag) {
        case ArrIndexTag:
            path.steps[--pos] = exp; exp = ((FnCallNode *)exp)->objfn; break;
        case DerefTag:
            path.steps[--pos] = exp; exp = ((StarNode *)exp)->vtexp; break;
        default:
            exp = ((CastNode *)exp)->exp; break;
        }
    }
    return path;
}

// A hollowed variable's release: its owning reference goes away as any owner
// does, and if that is the value's death, it dies hollow
void genlHollowRelease(GenState *gen, HollowNode *hnode) {
    VarDclNode *var = hnode->var;
    LLVMValueRef ref = LLVMBuildLoad2(gen->builder, genlType(gen, var->vtype), var->llvmvar, "hollowref");
    LLVMValueRef held = NULL;
    if ((var->flowtempflags & VarPartFlag) && var->llvmflag)
        held = LLVMBuildLoad2(gen->builder, LLVMInt8TypeInContext(gen->context), var->llvmflag, "held");
    genlHollowReleaseRef(gen, ref, var, hnode->moved, held);
}

// A drop flag of a variable with VarPartFlag holds, above its two low bits (a
// DropFlagState), one bit for each of the first five moves that may hollow it
// (VarDclNode.hollowuse, in order) and one shared by every later one
#define PartFlagBits 5
static uint32_t genlPartBit(Nodes *list, INode *item) {
    INode **nodesp;
    uint32_t cnt;
    uint32_t index = 0;
    if (list != NULL) {
        for (nodesFor(list, cnt, nodesp)) {
            if (*nodesp == item)
                return 1u << (2 + (index < PartFlagBits ? index : PartFlagBits));
            ++index;
        }
    }
    return 0xFC;
}

// The flagged variable's value is hollowed by the move through 'nameuse': its
// bit joins the others the flag holds
void genlDropFlagHollow(GenState *gen, VarDclNode *var, INode *nameuse) {
    if (!(var->flowtempflags & VarPartFlag)) {
        genlDropFlagSet(gen, var, DropFlagHollow);
        return;
    }
    if (var->llvmflag == NULL)
        return;
    LLVMTypeRef i8 = LLVMInt8TypeInContext(gen->context);
    LLVMValueRef held = LLVMBuildLoad2(gen->builder, i8, var->llvmflag, "held");
    LLVMValueRef kept = LLVMBuildAnd(gen->builder, held, LLVMConstInt(i8, 0xFC, 0), "keptmoves");
    uint32_t bits = DropFlagHollow | genlPartBit(var->hollowuse, nameuse);
    LLVMBuildStore(gen->builder, LLVMBuildOr(gen->builder, kept, LLVMConstInt(i8, bits, 0), "moves"), var->llvmflag);
}

// Generate the release for the paths that happened: each path not sure to
// have happened is chosen by its bit, and the release is made for every way
// they come out
static void genlHollowChoose(GenState *gen, LLVMValueRef ref, RefNode *reftype, MovedPath *paths, int npaths,
    int at, MovedPath *chosen, int nchosen) {
    while (at < npaths && paths[at].active == NULL)
        chosen[nchosen++] = paths[at++];
    if (at == npaths) {
        genlRegionDealiasPart(gen, ref, reftype, nchosen ? chosen : NULL, nchosen, 0);
        return;
    }
    LLVMBasicBlockRef yes = genlInsertBlock(gen, "moved");
    LLVMBasicBlockRef no = genlInsertBlock(gen, "kept");
    LLVMBasicBlockRef end = genlInsertBlock(gen, "movedone");
    LLVMBuildCondBr(gen->builder, paths[at].active, yes, no);
    LLVMPositionBuilderAtEnd(gen->builder, yes);
    chosen[nchosen] = paths[at];
    genlHollowChoose(gen, ref, reftype, paths, npaths, at + 1, chosen, nchosen + 1);
    LLVMBuildBr(gen->builder, end);
    LLVMPositionBuilderAtEnd(gen->builder, no);
    genlHollowChoose(gen, ref, reftype, paths, npaths, at + 1, chosen, nchosen);
    LLVMBuildBr(gen->builder, end);
    LLVMPositionBuilderAtEnd(gen->builder, end);
}

// The same for the owning reference 'ref' of variable 'var' held somewhere
// else than its own storage (a parked record's field), out of whose referent
// the moves 'moved' took what they name. A variable with VarPartFlag took
// them on some paths and others on others: its flag value 'held' says which.
void genlHollowReleaseRef(GenState *gen, LLVMValueRef ref, VarDclNode *var, Nodes *moved, LLVMValueRef held) {
    RefNode *reftype = (RefNode *)itypeGetTypeDcl(var->vtype);
    int npaths = moved->used;
    MovedPath *paths = (MovedPath *)memAllocBlk(npaths * sizeof(MovedPath));
    for (int i = 0; i < npaths; ++i)
        paths[i] = genlMovedPath(nodesGet(moved, i), NULL);
    if (held == NULL || !(var->flowtempflags & VarPartFlag)) {
        genlRegionDealiasPart(gen, ref, reftype, paths, npaths, 0);
        return;
    }
    // At most this many moves are chosen at run time (a branch for each); the
    // rest are taken as having happened, which can leak but not free twice
    LLVMTypeRef i8 = LLVMInt8TypeInContext(gen->context);
    int choices = 0;
    for (int i = 0; i < npaths; ++i) {
        INode *use = NULL;
        INode **nodesp;
        uint32_t cnt;
        uint32_t index = 0;
        for (nodesFor(var->hollowall, cnt, nodesp)) {
            if (*nodesp == nodesGet(moved, i)) {
                use = nodesGet(var->hollowuse, index);
                break;
            }
            ++index;
        }
        if (use == NULL || choices == 4)
            continue;
        uint32_t bit = genlPartBit(var->hollowuse, use);
        LLVMValueRef has = LLVMBuildAnd(gen->builder, held, LLVMConstInt(i8, bit, 0), "hasmove");
        paths[i].active = LLVMBuildICmp(gen->builder, LLVMIntNE, has, LLVMConstInt(i8, 0, 0), "moved");
        ++choices;
    }
    MovedPath *chosen = (MovedPath *)memAllocBlk(npaths * sizeof(MovedPath));
    genlHollowChoose(gen, ref, reftype, paths, npaths, 0, chosen, 0);
}

// A temporary is kept in a slot of its own as it is made, which its death
// reads at the end of its statement, unless it is never to be finalized
LLVMValueRef genlTempKeep(GenState *gen, TempNode *temp, LLVMValueRef val) {
    LLVMValueRef slot = genlAlloca(gen, genlType(gen, temp->vtype), "temp");
    LLVMBuildStore(gen->builder, val, slot);
    if (temp->kept)
        return slot;
    if (gen->tempcnt == gen->tempmax) {
        uint32_t newmax = gen->tempmax ? gen->tempmax * 2 : 16;
        GenTemp *temps = (GenTemp *)memAllocBlk(newmax * sizeof(GenTemp));
        if (gen->tempcnt)
            memcpy(temps, gen->temps, gen->tempcnt * sizeof(GenTemp));
        gen->temps = temps;
        gen->tempmax = newmax;
    }
    gen->temps[gen->tempcnt].slot = slot;
    gen->temps[gen->tempcnt].temp = temp;
    // In a split method a seam may give a lock's guard back before its
    // statement ends, so whether it still holds its lock there is a flag
    gen->temps[gen->tempcnt++].held = gen->seams && awaitIsGuardType(temp->vtype) ? genlHeldBegin(gen) : NULL;
    return slot;
}

// A temporary's death: as a local's at its scope's end (genlFinalizeAt), or,
// where a value moved out through it, as a hollowed variable's. A lock's
// guard a seam may have given back already dies only where it has not
void genlTempRelease(GenState *gen, GenTemp *entry) {
    if (entry->held) {
        LLVMValueRef held = entry->held;
        entry->held = NULL;
        LLVMBasicBlockRef endblk = genlHeldIf(gen, held);
        genlTempRelease(gen, entry);
        genlDropFlagEnd(gen, endblk);
        entry->held = held;
        return;
    }
    TempNode *temp = entry->temp;
    if (temp->moved == NULL) {
        genlFinalizeAt(gen, entry->slot, temp->vtype);
        return;
    }
    RefNode *reftype = (RefNode *)itypeGetTypeDcl(temp->vtype);
    int npaths = temp->moved->used;
    MovedPath *paths = (MovedPath *)memAllocBlk(npaths * sizeof(MovedPath));
    for (int i = 0; i < npaths; ++i)
        paths[i] = genlMovedPath(nodesGet(temp->moved, i), (INode *)temp);
    LLVMValueRef ref = LLVMBuildLoad2(gen->builder, genlType(gen, temp->vtype), entry->slot, "hollowtemp");
    genlRegionDealiasPart(gen, ref, reftype, paths, npaths, 0);
}

// Each copied out before its death is generated, which may generate another
// function (a drop), whose own temporaries come and go above these
void genlTempsEnd(GenState *gen, uint32_t mark) {
    while (gen->tempcnt > mark) {
        GenTemp entry = gen->temps[--gen->tempcnt];
        genlTempRelease(gen, &entry);
    }
}

void genlTempsJump(GenState *gen, uint32_t mark) {
    for (uint32_t index = gen->tempcnt; index > mark; ) {
        GenTemp entry = gen->temps[--index];
        genlTempRelease(gen, &entry);
    }
}

// Up to this many owners gained at once, 'aliasRef' is called in line, once for
// each: the optimizer pipeline (genllvm.c) runs no loop pass, so only calls
// written out fold, for an 'aliasRef' that adds to a count, into one addition
#define RegionAliasUnroll 16

// A counted reference gains 'amount' owners: its region's 'aliasRef' is called
// once for each, and beyond RegionAliasUnroll in a loop. A negative amount is
// owners going away. Every holder flow analysis counts today is one at a time
// (an array's contents copy a repeated value into each element, arraylit.c),
// so the amount it asks for is 1.
void genlRegionAlias(GenState *gen, LLVMValueRef ref, long long amount, RefNode *refnode) {
    if (amount < 0) {
        for (long long i = 0; i < -amount; ++i)
            genlRegionDealias(gen, ref, refnode);
        return;
    }
    FnDclNode *aliasmeth = regionMethod(refnode->region, aliasRefMethodName);
    if (aliasmeth == NULL || amount == 0)
        return;
    LLVMValueRef header = genlOwnerHeader(gen, ref, genlRefPtr(gen, ref, refnode), refnode);
    if (amount <= RegionAliasUnroll) {
        for (long long i = 0; i < amount; ++i)
            genlRegionCall(gen, aliasmeth, header);
        return;
    }
    LLVMTypeRef usize = genlType(gen, (INode*)usizeType);
    LLVMBasicBlockRef entryblk = LLVMGetInsertBlock(gen->builder);
    LLVMBasicBlockRef doneblk = genlInsertBlock(gen, "aliasdone");
    LLVMBasicBlockRef loopblk = genlInsertBlock(gen, "aliasloop");
    LLVMBuildBr(gen->builder, loopblk);
    LLVMPositionBuilderAtEnd(gen->builder, loopblk);
    LLVMValueRef counter = LLVMBuildPhi(gen->builder, usize, "aliascount");
    genlRegionCall(gen, aliasmeth, header);
    LLVMValueRef next = LLVMBuildAdd(gen->builder, counter, LLVMConstInt(usize, 1, 0), "aliasnext");
    LLVMValueRef more = LLVMBuildICmp(gen->builder, LLVMIntULT, next, LLVMConstInt(usize, amount, 0), "aliasmore");
    // The call may have split the loop's block, so the back edge leaves from
    // wherever the builder is now
    LLVMBasicBlockRef loopend = LLVMGetInsertBlock(gen->builder);
    LLVMBuildCondBr(gen->builder, more, loopblk, doneblk);
    LLVMValueRef incoming[2] = { LLVMConstInt(usize, 0, 0), next };
    LLVMBasicBlockRef fromblks[2] = { entryblk, loopend };
    LLVMAddIncoming(counter, incoming, fromblks, 2);
    LLVMPositionBuilderAtEnd(gen->builder, doneblk);
}

// The fat reference to a body: its pointer, then the count of its elements
static LLVMValueRef genlFatRef(GenState *gen, LLVMTypeRef fattype, LLVMValueRef ptr, LLVMValueRef count) {
    LLVMValueRef ref = LLVMGetUndef(fattype);
    ref = LLVMBuildInsertValue(gen->builder, ref, ptr, 0, "fatptr");
    return LLVMBuildInsertValue(gen->builder, ref, count, 1, "fatcount");
}

// An allocation, 'Rc[mut, Node](1)', or of a finished value moved in,
// 'Rc[i32](5)': a reference to the value made in its region's memory,
// or, for 'trynew', null (None) when that memory could not be had. In order:
//
//   args = the value init's arguments, evaluated   (or the finished value)
//   p = R.alloc(size{, record})                    (memory only)
//   if p is null: panic naming the size, or give None
//   [traced region: zero the value part if it holds traced references,
//    and root p, before anything else runs]
//   p.region.init()                                (fills the header in place)
//   p.perm.init()                                  (a lock permission's part)
//   T.init(&new p.value, args)                     (or store the finished value,
//                                                   or fill an array's contents)
//   p.value's address, the reference
//
// A traced region's 'alloc' may collect, and so may anything after it that
// allocates: an init's own allocations. The arguments are evaluated before
// 'alloc', their traced parts births rooted as they are made, so 'alloc'
// collects with nothing half made. The new block is linked into the
// collector's heap by 'alloc', so it is rooted at once, its value part null
// until filled: a step during the inits finds it through its root, reads its
// fields as null or filled, and a store into it takes the write barrier, as
// any store through a reference does.
LLVMValueRef genlallocref(GenState *gen, RefNode *allocatenode) {
    RefNode *reftype = (RefNode*)itypeGetTypeDcl(allocatenode->vtype);
    LLVMTypeRef reftypellvm = genlType(gen, (INode*)reftype);  // Make sure typeinfo is populated
    if (reftype->tag != RefTag) {
        // A fallible allocation is typed 'Option[&T]', and what is wanted here is
        // the '&T' that wrapping hid. It is the field of whichever variant carries
        // one: every variant's first field is the discriminant the enum gave it,
        // and only the value-carrying variant declares another. Found that way
        // rather than by position or by name, so neither the order Option declares
        // its variants in nor what they are called is baked in here.
        assert(reftype->tag == StructTag && (allocatenode->flags & FlagQues) && "Should be Option type");
        StructNode *optionEnum = (StructNode*)reftype;
        INode **variantp;
        uint32_t variantcnt;
        for (nodesFor(optionEnum->derived, variantcnt, variantp)) {
            INode **fldp;
            uint32_t cnt;
            for (nodelistFor(&((StructNode*)*variantp)->fields, cnt, fldp)) {
                if (!((*fldp)->flags & IsTagField))
                    reftype = (RefNode*)itypeGetTypeDcl(((IExpNode*)*fldp)->vtype);
            }
        }
        assert(reftype->tag == RefTag && "Option type did not have reftype");
    }
    genlRefTypeSetup(gen, reftype);
    INode *region = itypeGetTypeDcl(reftype->region);
    INode *perm = itypeGetTypeDcl(reftype->perm);
    // The value's own type, not its field's (which may carry padding before a variant)
    INode *bodyelem = itypeLenBodyElem(reftype->vtexp);
    LLVMTypeRef valuetypllvm = genlType(gen, bodyelem ? bodyelem : reftype->vtexp);
    LLVMTypeRef valueptrtyp = LLVMPointerType(valuetypllvm, 0);

    // Calculate how much memory space we need to allocate
    long long allocsize = LLVMABISizeOfType(gen->datalayout, reftype->typeinfo->structype);
    // A value with no size, and no header, is still a block of its own that is freed
    // as any is: the smallest one (an owner of a callable that holds nothing)
    if (allocsize == 0)
        allocsize = 1;
    LLVMValueRef sizeval = LLVMConstInt(genlType(gen, (INode*)usizeType), allocsize, 0);

    // A body whose length the reference carries is allocated by copying a
    // borrow of one: the header, then as many elements as it has. Its length
    // is not known until the borrow is evaluated, below.
    int fat = refIsFat(reftype);
    INode *elemtype = fat ? itypeLenBodyElem(reftype->vtexp) : NULL;
    LLVMValueRef count = NULL;
    unsigned long long spare = 0;    // the byte kept after a fat body's elements, if any

    // The arguments first, in every region: a declared init's (filled in place
    // below), or the value itself, the implicit init's literal or a finished
    // value moved in, 'Rc[i32](5)', stored below
    // An array's contents are not evaluated here but filled in place below
    INode *valnode = allocatenode->vtexp;
    FnCallNode *declinit = valnode->tag == FnCallTag && (valnode->flags & FlagNew) ? (FnCallNode*)valnode : NULL;
    ArrayNode *contents = (allocatenode->flags & FlagAllocFill) ? (ArrayNode*)valnode : NULL;
    LLVMValueRef *initargs = NULL;
    LLVMValueRef value = NULL;
    if (declinit)
        initargs = genlNewArgs(gen, declinit);
    else if (contents == NULL)
        value = genlExpr(gen, valnode);
    if (fat) {
        LLVMTypeRef usize = genlType(gen, (INode*)usizeType);
        unsigned long long header = LLVMOffsetOfElement(gen->datalayout, reftype->typeinfo->structype, ValueField);
        unsigned long long elemsize = LLVMABISizeOfType(gen->datalayout, valuetypllvm);
        count = LLVMBuildExtractValue(gen->builder, value, 1, "count");
        // One byte more than the elements: the NUL that text always keeps after
        // its bytes. An 'Array[T]' keeps nothing there, so it takes only what
        // its elements take, except that an empty one with no header (a 'Uni')
        // would ask its region for no memory at all
        spare = itypeIsArrayBody(reftype->vtexp) && header > 0 ? 0 : 1;
        sizeval = LLVMBuildAdd(gen->builder, LLVMConstInt(usize, header + spare, 0),
            LLVMBuildMul(gen->builder, count, LLVMConstInt(usize, elemsize, 0), "bytes"), "allocsize");
    }

    // Do region allocation (using its alloc method) and then bitcast to multi-layered-struct ptr.
    // An 'alloc' that asks for it is handed the value type's record after the
    // size. One that does not is called with the size alone, exactly as
    // before records existed.
    FnDclNode *allocmeth = (FnDclNode*)iTypeFindFnField(region, allocMethodName);
    LLVMValueRef allocargs[2];
    uint32_t allocargcnt = 1;
    allocargs[0] = sizeval;
    if (regionAllocTakesRecord(region)) {
        VarDclNode *recparm = (VarDclNode *)nodesGet(((FnSigNode *)itypeGetTypeDcl(allocmeth->vtype))->parms, 1);
        allocargs[allocargcnt++] = genlTypeRecord(gen, fat ? elemtype : reftype->vtexp, recparm->vtype);
    }
    LLVMValueRef malloc = genlFnCallInternal(gen, SimpleDispatch, (INode*)allocmeth, allocargcnt, allocargs, NULL);
    LLVMValueRef ptrstructype = LLVMBuildBitCast(gen->builder, malloc, reftype->typeinfo->ptrstructype, "");

    // Handle when allocation fails (returns NULL pointer)
    LLVMValueRef isNull = LLVMBuildIsNull(gen->builder, ptrstructype, "isnull");
    LLVMBasicBlockRef endif = genlInsertBlock(gen, "endif");
    LLVMBasicBlockRef initblk = genlInsertBlock(gen, "initblk");
    LLVMValueRef blkvals[2];
    LLVMBasicBlockRef blks[2];

    // Generate null/panic block, used when alloc returns 0
    LLVMBasicBlockRef panicblk = genlInsertBlock(gen, "panicblk");
    LLVMBuildCondBr(gen->builder, isNull, panicblk, initblk);
    LLVMPositionBuilderAtEnd(gen->builder, panicblk);
    // A plain allocation panics, reporting the size asked for; a fallible one
    // ('?') answers the null, which is None
    unsigned nulls = 0;
    if (!(allocatenode->flags & FlagQues))
        genlPanic(gen, (INode*)allocatenode, PanicAlloc, &sizeval);
    else {
        blkvals[0] = LLVMBuildBitCast(gen->builder, ptrstructype, valueptrtyp, "");
        if (fat)
            blkvals[0] = genlFatRef(gen, reftypellvm, blkvals[0], count);
        // The phi's predecessor is whatever block the builder ended up in, which is not
        // necessarily the block we positioned it in: generating the value above may have
        // emitted branches of its own, splitting the block it started in.
        blks[0] = LLVMGetInsertBlock(gen->builder);
        LLVMBuildBr(gen->builder, endif);
        nulls = 1;
    }
    LLVMPositionBuilderAtEnd(gen->builder, initblk);
    LLVMValueRef valuep = LLVMBuildStructGEP2(gen->builder, reftype->typeinfo->structype, ptrstructype, ValueField, ""); // Point to value

    // Before anything else runs: a value holding traced references reads as
    // null until it is filled, and a traced region's new block is rooted in a
    // slot of its own while it is filled
    // An array is zeroed by a memset rather than one store of the whole, which
    // LLVM takes apart element by element (genlArrayLitInto)
    if (itypeHoldsTraced(reftype->vtexp)) {
        if (itypeGetTypeDcl(reftype->vtexp)->tag == ArrayTag)
            LLVMBuildMemSet(gen->builder, valuep, LLVMConstInt(LLVMInt8TypeInContext(gen->context), 0, 0),
                LLVMConstInt(genlType(gen, (INode*)usizeType), LLVMABISizeOfType(gen->datalayout, valuetypllvm), 0),
                LLVMABIAlignmentOfType(gen->datalayout, valuetypllvm));
        else
            LLVMBuildStore(gen->builder, LLVMConstNull(valuetypllvm), valuep);
    }
    int traced = regionIsTraced(region);
    LLVMValueRef fillroot = NULL;
    if (traced && gen->fn && itypeHoldsRooted((INode*)reftype)) {
        fillroot = genlAlloca(gen, reftypellvm, "filling");
        genlRootNote(gen, fillroot, (INode*)reftype);
        LLVMBuildStore(gen->builder, fat ? genlFatRef(gen, reftypellvm, valuep, count) : valuep, fillroot);
    }

    // The region's 'init', if it has one, fills the header in place: its self
    // is the header's address
    INode *reginitmeth = iTypeFindFnField(region, initMethodName);
    if (reginitmeth) {
        LLVMValueRef regionp = LLVMBuildStructGEP2(gen->builder, reftype->typeinfo->structype, ptrstructype, 0, "region");
        genlFnCallInternal(gen, SimpleDispatch, (INode*)reginitmeth, 1, &regionp, NULL);
    }

    // Then a locked permission's 'init', the same way, on its part of the block
    INode *perminitmeth = NULL;
    if (perm->tag == StructTag) {
        perminitmeth = iTypeFindFnField(perm, initMethodName);
        if (perminitmeth) {
            LLVMValueRef permp = LLVMBuildStructGEP2(gen->builder, reftype->typeinfo->structype, ptrstructype, 1, "perm");
            genlFnCallInternal(gen, SimpleDispatch, (INode*)perminitmeth, 1, &permp, NULL);
        }
    }

    // Then the value: a declared init fills it in place, its stores taking the
    // barrier as any store through a reference does; a value already made is
    // stored. That store needs the barrier only where an init ran between the
    // root and it, which could have collected: otherwise nothing can have
    // finished with the new block yet. A body of elements copies the borrow's
    // elements in.
    if (fat) {
        LLVMValueRef bytes = LLVMBuildMul(gen->builder, count,
            LLVMConstInt(genlType(gen, (INode*)usizeType), LLVMABISizeOfType(gen->datalayout, valuetypllvm), 0), "bytes");
        unsigned align = LLVMABIAlignmentOfType(gen->datalayout, valuetypllvm);
        LLVMBuildMemCpy(gen->builder, valuep, align, LLVMBuildExtractValue(gen->builder, value, 0, "source"), align, bytes);
        // The source keeps its elements, so each counted reference in a copy
        // is one more owner, as for any copy (a fixed array's: genlAliasHeld)
        if (flowIsRcRef(elemtype) || flowHeldCounted(elemtype))
            genlEachElem(gen, valuep, count, elemtype, genlAliasElem, 1);
        // The NUL after the bytes, which a C string needs and the count leaves out:
        // stored only where the allocation above made room for it. An 'Array[T]'
        // with a header asked for no spare byte, and one stored there would be
        // past the block, on top of the next block's heap header
        if (spare) {
            LLVMValueRef bytesptr = LLVMBuildBitCast(gen->builder, valuep,
                LLVMPointerType(LLVMInt8TypeInContext(gen->context), 0), "");
            LLVMValueRef nulptr = LLVMBuildGEP2(gen->builder, LLVMInt8TypeInContext(gen->context), bytesptr, &bytes, 1, "nul");
            LLVMBuildStore(gen->builder, LLVMConstInt(LLVMInt8TypeInContext(gen->context), 0, 0), nulptr);
        }
    }
    else if (declinit)
        genlNewFill(gen, declinit, initargs, valuep);
    // An array's contents are filled in place, an element at a time, each
    // value evaluated now; any of them may allocate, and so collect, so in a
    // traced region each store takes the barrier
    else if (contents)
        genlArrayLitInto(gen, contents, valuep, traced);
    else {
        LLVMBuildStore(gen->builder, value, valuep);
        if (traced && (reginitmeth || perminitmeth))
            genlBarrierAt(gen, valuep, reftype->vtexp);
    }
    // Filled, the reference moves to its destination: a local, which roots it,
    // or a birth's slot (genlExpr), stored before anything else can run. The
    // slot that held it while it was filled lets it go, so it is not kept
    // alive past its owners.
    if (fillroot)
        LLVMBuildStore(gen->builder, LLVMConstNull(reftypellvm), fillroot);
    blkvals[nulls] = fat ? genlFatRef(gen, reftypellvm, valuep, count) : valuep;

    // Finish up block, start new one, and return allocated. As above, an initial value
    // holding another allocation splits initblk, so the edge arrives from wherever the
    // builder now is rather than from initblk.
    blks[nulls] = LLVMGetInsertBlock(gen->builder);
    LLVMBuildBr(gen->builder, endif);
    LLVMPositionBuilderAtEnd(gen->builder, endif);
    LLVMValueRef phi = LLVMBuildPhi(gen->builder, reftypellvm, "allocphi");
    LLVMAddIncoming(phi, blkvals, blks, nulls + 1);
    return phi;
}

// Release what a variable holds: one owner of an owning reference, single or
// virtual, goes away. A tuple is one owner of each owning reference it
// carries, so each is released.
void genlReleaseOwning(GenState *gen, LLVMValueRef val, INode *type) {
    INode *typedcl = itypeGetTypeDcl(type);
    if (typedcl->tag == RefTag || typedcl->tag == VirtRefTag) {
        if (genlIsOwningRef(typedcl))
            genlRegionDealias(gen, val, (RefNode *)typedcl);
    }
    else if (typedcl->tag == TTupleTag) {
        INode **elemp;
        uint32_t cnt;
        unsigned index = 0;
        for (nodesFor(((TupleNode *)typedcl)->elems, cnt, elemp)) {
            if (flowIsOwningType(*elemp))
                genlReleaseOwning(gen, LLVMBuildExtractValue(gen->builder, val, index, ""), *elemp);
            ++index;
        }
    }
}

// A variable's drop flag (VarDropFlag), made as the variable begins -- its
// declaration, or the function's (or an inline body's) start for a parameter --
// holding what it begins with (DropFlagState). A byte the optimizer keeps in a
// register wherever it can, and folds away where a path's value is known.
void genlDropFlagBegin(GenState *gen, VarDclNode *var, int state) {
    if (!(var->flowtempflags & (VarDropFlag | VarSeamHeld)))
        return;
    LLVMTypeRef i8 = LLVMInt8TypeInContext(gen->context);
    // A generator's local that lives across a seam keeps its flag in the
    // frame, found when the function began (genlGenBegin)
    if (genlGenFrameFlag(gen, var)) {
        LLVMBuildStore(gen->builder, LLVMConstInt(i8, state, 0), var->llvmflag);
        return;
    }
    char name[256];
    snprintf(name, sizeof(name), "%s.held", &var->namesym->namestr);
    var->llvmflag = genlAlloca(gen, i8, name);
    LLVMBuildStore(gen->builder, LLVMConstInt(i8, state, 0), var->llvmflag);
}

// A flagged variable's value arrives, or leaves, here
void genlDropFlagSet(GenState *gen, VarDclNode *var, int state) {
    if (!(var->flowtempflags & (VarDropFlag | VarSeamHeld)) || var->llvmflag == NULL)
        return;
    LLVMBuildStore(gen->builder, LLVMConstInt(LLVMInt8TypeInContext(gen->context), state, 0), var->llvmflag);
}

// Code that runs only when a flagged variable holds 'state': the block after
// it, for genlDropFlagEnd
LLVMBasicBlockRef genlDropFlagIf(GenState *gen, VarDclNode *var, int state) {
    LLVMTypeRef i8 = LLVMInt8TypeInContext(gen->context);
    LLVMValueRef held = LLVMBuildLoad2(gen->builder, i8, var->llvmflag, "held");
    if (state == DropFlagHollow && (var->flowtempflags & VarPartFlag))
        held = LLVMBuildAnd(gen->builder, held, LLVMConstInt(i8, 3, 0), "state");
    LLVMValueRef is = LLVMBuildICmp(gen->builder, LLVMIntEQ, held, LLVMConstInt(i8, state, 0), "isheld");
    LLVMBasicBlockRef doblk = genlInsertBlock(gen, "dropflag");
    LLVMBasicBlockRef endblk = genlInsertBlock(gen, "dropflagdone");
    // genlInsertBlock puts each right after the current block: the release first
    LLVMMoveBasicBlockBefore(doblk, endblk);
    LLVMBuildCondBr(gen->builder, is, doblk, endblk);
    LLVMPositionBuilderAtEnd(gen->builder, doblk);
    return endblk;
}

void genlDropFlagEnd(GenState *gen, LLVMBasicBlockRef endblk) {
    LLVMBuildBr(gen->builder, endblk);
    LLVMPositionBuilderAtEnd(gen->builder, endblk);
}

// One entry of a release list: a variable listed itself dies in place -- an
// owning reference, or a tuple or an array whose elements have anything to do
// as they die (flowVarRelease) -- and a struct or an enum is listed as its
// drop's call, a hollowed owner as its HollowNode. A variable whose state
// differs by path has each release wrapped in a DropFlagNode.
void genlDealiasNode(GenState *gen, INode *node) {
    if (node->tag == VarDclTag) {
        VarDclNode *var = (VarDclNode *)node;
        // A lock's guard a seam may have given back already (VarSeamHeld)
        if ((var->flowtempflags & VarSeamHeld) && var->llvmflag) {
            LLVMBasicBlockRef endblk = genlDropFlagIf(gen, var, DropFlagWhole);
            genlFinalizeAt(gen, var->llvmvar, var->vtype);
            genlDropFlagEnd(gen, endblk);
            return;
        }
        genlFinalizeAt(gen, var->llvmvar, var->vtype);
    }
    else if (node->tag == DropFlagTag) {
        DropFlagNode *test = (DropFlagNode *)node;
        if (test->var->llvmflag == NULL) {
            errorUnreachable(node, "a release guarded by a drop flag its variable was never given");
            return;
        }
        LLVMBasicBlockRef endblk = genlDropFlagIf(gen, test->var, test->state);
        if (node->flags & FlagLockGive) {
            // A guard given back at its borrow's last use: it releases as it
            // does at its scope's end, and the scope's end then finds it gone
            genlFinalizeAt(gen, test->var->llvmvar, test->var->vtype);
            genlDropFlagSet(gen, test->var, DropFlagEmpty);
        }
        else
            genlDealiasNode(gen, test->release);
        genlDropFlagEnd(gen, endblk);
    }
    // Generate function calls that drop/dealias values
    else {
        genlExpr(gen, node);
    }
}

// A name use a value moves out of, or out through (flowMoveSource marked it):
// the drop flag of the variable owning the value, if it has one, says it no
// longer holds it, or holds it hollow
void genlDropFlagUse(GenState *gen, INode *nameuse) {
    if (!(nameuse->flags & (FlagMoveOut | FlagHollowOut)))
        return;
    VarDclNode *var = (VarDclNode *)((NameUseNode *)nameuse)->dclnode;
    if (var->tag != VarDclTag)
        return;
    if (nameuse->flags & FlagHollowOut)
        genlDropFlagHollow(gen, flowDropOwner(var), nameuse);
    else
        genlDropFlagSet(gen, flowDropOwner(var), DropFlagEmpty);
}

// Progressively dealias or drop all declared variables in nodes list
void genlDealiasNodes(GenState *gen, Nodes *nodes) {
    if (nodes == NULL)
        return;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(nodes, cnt, nodesp))
        genlDealiasNode(gen, *nodesp);
}
