/** Type generation via LLVM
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

// Generate the thunk that fills a vtable slot a folded method satisfies.
//
// Through a virtual reference the concrete type is erased: the call site holds
// an object pointer and a vtable and cannot know that this type folded the
// method through a field, so the shift from the object to that field has to
// happen behind the slot. The thunk is a function of the slot's own type whose
// body shifts the receiver one hop per field on the path -- an address for a
// field held by value, a load for one held through a reference or pointer --
// and tail-calls the method. It is a method in everything but name and
// namespace: nothing in the language can name it, and no slot a declared method
// fills has one.
static LLVMValueRef genlVtableThunk(GenState *gen, Vtable *vtable, VtableImpl *impl, unsigned int pos,
        FnDclNode *meth, Nodes *path) {
    char symbol[2048];
    FnDclNode *slot = (FnDclNode*)nodesGet(vtable->methfld, pos);
    LLVMValueRef fn = LLVMAddFunction(gen->module, nameVtableThunk(symbol, impl->structdcl, vtable->trait, slot->namesym),
        genlVtableSlotFnType(gen, slot));
    genlLinkage(fn, NULL, GenlDefined);
    genlComdat(gen, fn);

    // Its own builder: a vtable is built while some other function may be
    LLVMBuilderRef svbuilder = gen->builder;
    gen->builder = LLVMCreateBuilderInContext(gen->context);
    LLVMPositionBuilderAtEnd(gen->builder, LLVMAppendBasicBlockInContext(gen->context, fn, "entry"));

    // The receiver arrives erased; shift it to the field the method was folded
    // through. 'recvtype' is the Cone type 'recv' points at.
    INode *recvtype = impl->structdcl;
    LLVMValueRef recv = LLVMBuildBitCast(gen->builder, LLVMGetParam(fn, 0),
        LLVMPointerType(genlType(gen, recvtype), 0), "");
    INode **nodesp;
    uint32_t cnt;
    // A method folded from a body the type lends: the path is the lending
    // method alone, called with the receiver, and the borrow it gives (the
    // body's reference, a pointer and a count) is the method's self
    FnDclNode *lender = path->used == 1 && nodesGet(path, 0)->tag == FnDclTag ? (FnDclNode*)nodesGet(path, 0) : NULL;
    if (lender) {
        if (lender->llvmvar == NULL)
            genlGloFnName(gen, lender);
        LLVMTypeRef lenderself = LLVMTypeOf(LLVMGetParam(lender->llvmvar, 0));
        LLVMValueRef lendarg = LLVMBuildBitCast(gen->builder, recv, lenderself, "");
        recv = LLVMBuildCall2(gen->builder, genlType(gen, lender->vtype), lender->llvmvar, &lendarg, 1, "lent");
        if (meth->llvmvar == NULL)
            genlGloFnName(gen, meth);
    }
    else {
        for (nodesFor(path, cnt, nodesp)) {
            FieldDclNode *field = (FieldDclNode*)*nodesp;
            recv = LLVMBuildStructGEP2(gen->builder, genlType(gen, recvtype), recv, field->index, &field->namesym->namestr);
            INode *fldtype = itypeGetTypeDcl(field->vtype);
            if (fldtype->tag == RefTag || fldtype->tag == PtrTag) {
                recv = LLVMBuildLoad2(gen->builder, genlType(gen, fldtype), recv, "");
                recvtype = genlPointee(fldtype);
            }
            else
                recvtype = fldtype;
        }

        // The method takes its self as it declared it: a pointer, or the value
        if (meth->llvmvar == NULL)
            genlGloFnName(gen, meth);
        LLVMTypeRef selftype = LLVMTypeOf(LLVMGetParam(meth->llvmvar, 0));
        if (LLVMGetTypeKind(selftype) == LLVMPointerTypeKind)
            recv = LLVMBuildBitCast(gen->builder, recv, selftype, "");
        else
            recv = LLVMBuildLoad2(gen->builder, genlType(gen, recvtype), recv, "");
    }

    unsigned int argcnt = LLVMCountParams(fn);
    LLVMValueRef *args = (LLVMValueRef *)memAllocBlk(argcnt * sizeof(LLVMValueRef));
    args[0] = recv;
    unsigned int argi;
    for (argi = 1; argi < argcnt; ++argi)
        args[argi] = LLVMGetParam(fn, argi);
    LLVMValueRef call = LLVMBuildCall2(gen->builder, genlType(gen, meth->vtype), meth->llvmvar, args, argcnt, "");
    LLVMSetTailCall(call, 1);
    LLVMBuildRet(gen->builder, call);

    LLVMDisposeBuilder(gen->builder);
    gen->builder = svbuilder;
    return fn;
}

// The function that fills a slot with an 'inline' method. An inline method has no
// symbol of its own, since each caller expands its body, but a slot holds an
// address. So the slot gets a function of its own whose body is that expansion:
// it takes the slot's parameters, expands the method over them as a call
// would, and returns what the expansion gives. Like a thunk, it is a function
// in everything but name, and generated as one nested in whatever is being
// generated, so the generator's state for that is set aside around it.
static LLVMValueRef genlVtableInlineFn(GenState *gen, Vtable *vtable, VtableImpl *impl, unsigned int pos,
        FnDclNode *meth) {
    char symbol[2048];
    FnDclNode *slot = (FnDclNode*)nodesGet(vtable->methfld, pos);
    LLVMTypeRef fntype = genlVtableSlotFnType(gen, slot);
    LLVMValueRef fn = LLVMAddFunction(gen->module, nameVtableThunk(symbol, impl->structdcl, vtable->trait, slot->namesym), fntype);
    genlLinkage(fn, NULL, GenlDefined);
    genlComdat(gen, fn);

    LLVMValueRef svfn = gen->fn;
    LLVMBuilderRef svbuilder = gen->builder;
    LLVMValueRef svallocaPoint = gen->allocaPoint;
    INode *svfnblock = gen->fnblock;
    FnDclNode *svfndcl = gen->fndcl;
    int svexitzero = gen->exitzero;
    uint32_t svtempbase = gen->tempbase;
    GenRoots svroots;
    genlRootsSave(gen, &svroots);
    Nodes *svseams = gen->seams;
    gen->seams = NULL;
    gen->tempbase = gen->tempcnt;
    gen->fn = fn;
    // Not the method's own block: its returns are breaks out of the expansion
    gen->fnblock = NULL;
    gen->fndcl = meth;
    gen->exitzero = 0;

    if (gen->opt->debuginfo) {
        LLVMMetadataRef difile = genlDiFile(gen, (INode*)meth);
        LLVMMetadataRef sptype = LLVMDIBuilderCreateSubroutineType(gen->dibuilder, difile, NULL, 0, 0);
        LLVMMetadataRef sp = LLVMDIBuilderCreateFunction(gen->dibuilder, difile,
            symbol, strlen(symbol), symbol, strlen(symbol), difile, meth->linenbr, sptype, 1, 1, meth->linenbr, 0, 0);
        LLVMSetSubprogram(fn, sp);
    }
    gen->builder = LLVMCreateBuilderInContext(gen->context);
    LLVMPositionBuilderAtEnd(gen->builder, LLVMAppendBasicBlockInContext(gen->context, fn, "entry"));
    if (gen->opt->debuginfo) {
        unsigned col = meth->srcp && meth->linep ? (unsigned)(meth->srcp - meth->linep) : 0;
        LLVMMetadataRef loc = LLVMDIBuilderCreateDebugLocation(gen->context, meth->linenbr, col, LLVMGetSubprogram(fn), NULL);
        LLVMSetCurrentDebugLocation2(gen->builder, loc);
    }
    gen->allocaPoint = LLVMBuildAlloca(gen->builder, LLVMInt32TypeInContext(gen->context), "alloca_point");

    unsigned int argcnt = LLVMCountParams(fn);
    LLVMValueRef *args = (LLVMValueRef *)memAllocBlk((argcnt ? argcnt : 1) * sizeof(LLVMValueRef));
    for (unsigned int argi = 0; argi < argcnt; ++argi)
        args[argi] = LLVMGetParam(fn, argi);
    LLVMValueRef ret = genlFnCallInternal(gen, SimpleDispatch, (INode*)meth, argcnt, args, NULL);
    if (LLVMGetTypeKind(LLVMGetReturnType(fntype)) == LLVMVoidTypeKind)
        LLVMBuildRetVoid(gen->builder);
    else if (ret == NULL)
        LLVMBuildRet(gen->builder, LLVMGetUndef(LLVMGetReturnType(fntype)));
    else
        LLVMBuildRet(gen->builder, ret);
    genlRootFrame(gen);

    if (LLVMGetInstructionParent(gen->allocaPoint))
        LLVMInstructionEraseFromParent(gen->allocaPoint);
    LLVMDisposeBuilder(gen->builder);
    gen->builder = svbuilder;
    gen->fn = svfn;
    gen->allocaPoint = svallocaPoint;
    gen->fnblock = svfnblock;
    gen->fndcl = svfndcl;
    gen->exitzero = svexitzero;
    gen->tempcnt = gen->tempbase;
    gen->tempbase = svtempbase;
    gen->seams = svseams;
    genlRootsRestore(gen, &svroots);
    return fn;
}

// Generate a specific vtable value for some struct
static void genlVtableImpl(GenState *gen, Vtable *vtable, VtableImpl *impl, LLVMTypeRef vtableRef) {
    if (impl->llvmvtablep)
        return;
    // The global is published before its contents are worked out: building the
    // type record may generate a finalizer that coerces to this same trait,
    // and that coercion is answered with this global rather than a second one
    char symbol[2048];
    impl->llvmvtablep = LLVMAddGlobal(gen->module, vtableRef, nameVtableImpl(symbol, impl->structdcl, vtable->trait));

    // Ensure the struct has been "built", as we need to point to its fields and methods
    LLVMTypeRef structRef = genlType(gen, impl->structdcl);

    // Build structure containing vtable info
    LLVMValueRef implRef = LLVMGetUndef(vtableRef);
    INode **nodesp;
    uint32_t cnt;
    unsigned int pos = 0;
    for (nodesFor(impl->methfld, cnt, nodesp)) {
        LLVMValueRef val;
        if ((*nodesp)->tag == FieldDclTag) {
            // Calculate byte offset of the field
            FieldDclNode *fld = (FieldDclNode *)*nodesp;
            unsigned long long offset = LLVMOffsetOfElement(gen->datalayout, structRef, fld->index);
            val = LLVMConstInt(LLVMInt32TypeInContext(gen->context), offset, 0);
        }
        else {
            // Pointer to method. Recast so parameter types match later on.
            //
            // The symbol is asked for rather than assumed. A vtable is built the
            // first time a type mentioning it is generated, which happens while
            // the module's symbols are still being declared: a function whose
            // signature names '&<Shape' builds Shape's vtable, and any
            // implementer declared later in the file has no symbol yet. Asking
            // is idempotent, so a method already declared is untouched.
            FnDclNode *meth = (FnDclNode *)*nodesp;
            genlUnmadeDefect(meth);
            if (meth->llvmvar == NULL && !(meth->flags & FlagInline))
                genlGloFnName(gen, meth);
            LLVMTypeRef newfntyp = LLVMStructGetTypeAtIndex(vtableRef, pos);
            // A slot a folded method fills holds a thunk that shifts the
            // receiver to the field the method was folded through
            Nodes *path = impl->foldpaths ? (Nodes*)nodesGet(impl->foldpaths, pos) : NULL;
            if (path)
                val = genlVtableThunk(gen, vtable, impl, pos, meth, path);
            else if (meth->flags & FlagInline)
                val = genlVtableInlineFn(gen, vtable, impl, pos, meth);
            else
                val = LLVMBuildBitCast(gen->builder, meth->llvmvar, newfntyp, "");
        }
        implRef = LLVMBuildInsertValue(gen->builder, implRef, val, pos++, "vtable entry");
    }

    // The last slot: the implementer's type record (genlTypeRecordOf), what an
    // owning virtual reference's death reads the value's finalizer and
    // alignment from (genlVirtRecord). Null only in a compile whose core
    // declares no TypeRecord, where no owner can reach it (genlVirtRecord).
    StructNode *recnode = typeRecordStruct();
    LLVMValueRef rec = recnode ? genlTypeRecordOf(gen, impl->structdcl, recnode)
        : LLVMConstNull(LLVMStructGetTypeAtIndex(vtableRef, pos));
    implRef = LLVMBuildInsertValue(gen->builder, implRef, rec, pos, "vtable record");

    // Initialize the global variable holding vtable info
    LLVMSetGlobalConstant(impl->llvmvtablep, 1);
    // Every object that coerces this type to the trait builds this vtable, and
    // pattern matching compares its address: shared in a described build, so
    // one copy survives the link (genlVtableDefinition)
    genlLinkage(impl->llvmvtablep, NULL, genlVtableDefinition(gen));
    genlComdat(gen, impl->llvmvtablep);
    LLVMSetInitializer(impl->llvmvtablep, implRef);
}

// The vtable a plain function's reference converts through to a callable
// trait's virtual reference. The reference's data pointer is the function
// itself, and the vtable's one slot a stub of the slot's type that calls it:
// the receiver arrives erased, is the code pointer, and the other arguments go
// on to it as they came. Built once per trait and object.
LLVMValueRef genlFnStubVtable(GenState *gen, Vtable *vtable) {
    if (vtable->llvmfnvtable)
        return vtable->llvmfnvtable;
    StructNode *trait = (StructNode*)vtable->trait;
    FnDclNode *slot = (FnDclNode*)nodesGet(vtable->methfld, 0);
    LLVMTypeRef slottype = genlVtableSlotFnType(gen, slot);
    char symbol[2048];
    LLVMValueRef stub = LLVMAddFunction(gen->module, nameVtableStub(symbol, vtable->trait, 0), slottype);
    genlLinkage(stub, NULL, GenlDefined);
    genlComdat(gen, stub);

    LLVMBuilderRef svbuilder = gen->builder;
    gen->builder = LLVMCreateBuilderInContext(gen->context);
    LLVMPositionBuilderAtEnd(gen->builder, LLVMAppendBasicBlockInContext(gen->context, stub, "entry"));
    unsigned int argcnt = LLVMCountParams(stub);
    LLVMValueRef *args = (LLVMValueRef *)memAllocBlk(argcnt * sizeof(LLVMValueRef));
    unsigned int argi;
    for (argi = 1; argi < argcnt; ++argi)
        args[argi - 1] = LLVMGetParam(stub, argi);
    LLVMValueRef call = LLVMBuildCall2(gen->builder, genlType(gen, (INode*)trait->callsig),
        LLVMGetParam(stub, 0), args, argcnt - 1, "");
    LLVMSetTailCall(call, 1);
    if (LLVMGetTypeKind(LLVMGetReturnType(slottype)) == LLVMVoidTypeKind)
        LLVMBuildRetVoid(gen->builder);
    else
        LLVMBuildRet(gen->builder, call);
    LLVMDisposeBuilder(gen->builder);
    gen->builder = svbuilder;

    // The vtable: the stub, and no type record, which only an owner reads
    LLVMTypeRef vtableRef = vtable->llvmvtable;
    LLVMValueRef entry = LLVMGetUndef(vtableRef);
    entry = LLVMBuildInsertValue(gen->builder, entry, stub, 0, "stub");
    entry = LLVMBuildInsertValue(gen->builder, entry,
        LLVMConstNull(LLVMStructGetTypeAtIndex(vtableRef, 1)), 1, "norecord");
    vtable->llvmfnvtable = LLVMAddGlobal(gen->module, vtableRef, nameVtableStub(symbol, vtable->trait, 1));
    LLVMSetGlobalConstant(vtable->llvmfnvtable, 1);
    genlLinkage(vtable->llvmfnvtable, NULL, genlVtableDefinition(gen));
    genlComdat(gen, vtable->llvmfnvtable);
    LLVMSetInitializer(vtable->llvmfnvtable, entry);
    return vtable->llvmfnvtable;
}

// The function type of the vtable slot a method fills. A self parameter that
// is a reference is re-cast into *u8, so the one slot takes every implementer.
LLVMTypeRef genlVtableSlotFnType(GenState *gen, FnDclNode *meth) {
    FnSigNode *fnsig = (FnSigNode*)itypeGetTypeDcl(meth->vtype);
    LLVMTypeRef *param_types = (LLVMTypeRef *)memAllocBlk(fnsig->parms->used * sizeof(LLVMTypeRef));
    LLVMTypeRef *parm = param_types;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(fnsig->parms, cnt, nodesp)) {
        assert((*nodesp)->tag == VarDclTag);
        if (cnt == fnsig->parms->used && iexpGetTypeDcl(*nodesp)->tag == RefTag)
            *parm++ = LLVMPointerType(LLVMInt8TypeInContext(gen->context), 0);
        else
            *parm++ = genlType(gen, ((IExpNode *)*nodesp)->vtype);
    }
    return LLVMFunctionType(genlType(gen, fnsig->rettype), param_types, fnsig->parms->used, 0);
}

// How deeply type generation is nested (genlType)
static uint32_t genlTypeDepth = 0;
// The vtables whose implementers' globals wait for the outermost type (genlVtable)
static Nodes *genlVtablesLater = NULL;

// Build the globals that implement a vtable: one per implementer, and the list
// of them. Each measures its implementer: the field offsets it holds, and the
// size and alignment in the implementer's type record.
static void genlVtableImpls(GenState *gen, Vtable *vtable) {
    if (vtable->llvmvtables)
        return;
    LLVMTypeRef vtableRef = vtable->llvmvtable;
    LLVMValueRef *vtables = (LLVMValueRef *)memAllocBlk(vtable->impl->used * sizeof(LLVMValueRef *));
    LLVMValueRef *vtablesp = vtables;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(vtable->impl, cnt, nodesp)) {
        genlVtableImpl(gen, vtable, (VtableImpl*)*nodesp, vtableRef);
        *vtablesp++ = ((VtableImpl*)*nodesp)->llvmvtablep;
    }
    // An implementer's type record may have built the list already, through a
    // finalizer that needed this vtable whole
    if (vtable->llvmvtables)
        return;
    LLVMValueRef vtablelist = LLVMConstArray(LLVMPointerType(vtableRef, 0), vtables, vtable->impl->used);
    char listsymbol[2048];
    vtable->llvmvtables = LLVMAddGlobal(gen->module, LLVMTypeOf(vtablelist), nameVtableList(listsymbol, vtable->trait));
    LLVMSetGlobalConstant(vtable->llvmvtables, 1);
    // The list holds the implementers this compile saw, so it is one per
    // compilation unit and internal in a package compile too
    genlLinkage(vtable->llvmvtables, NULL, GenlDefined);
    genlComdat(gen, vtable->llvmvtables);
    LLVMSetInitializer(vtable->llvmvtables, vtablelist);
}

static void genlVtableType(GenState *gen, Vtable *vtable);

// Generate a vtable: its type, the virtual reference's, and the globals of its
// implementers. Asked again, it finishes whatever is not yet built.
//
// The globals wait while a type is being generated. A trait is reached from the
// middle of a struct's fields when the struct holds a virtual reference, and the
// struct may be one of the trait's own implementers ('struct One is Show {first:
// Uni[Show]}'), whose LLVM body is still unset there. Measured then it has size
// 0, and LLVM keeps that layout for the struct for good: every later allocation
// of it is too small. So genlType builds them once its outermost type is done.
void genlVtable(GenState *gen, Vtable *vtable) {
    if (vtable->llvmvtable == NULL)
        genlVtableType(gen, vtable);
    if (vtable->llvmvtables)
        return;
    if (genlTypeDepth > 0) {
        if (genlVtablesLater == NULL)
            genlVtablesLater = newNodes(8);
        nodesAdd(&genlVtablesLater, (INode*)vtable);
    }
    else
        genlVtableImpls(gen, vtable);
}

// Build the vtables whose globals waited for type generation to finish. One
// built here may generate types, which queue further vtables onto this list.
static void genlVtablesNow(GenState *gen) {
    static int draining = 0;
    if (draining || genlVtablesLater == NULL)
        return;
    draining = 1;
    for (uint32_t i = 0; i < genlVtablesLater->used; ++i)
        genlVtableImpls(gen, (Vtable*)nodesGet(genlVtablesLater, i));
    genlVtablesLater->used = 0;
    draining = 0;
}

// Generate a vtable type and the virtual reference's
static void genlVtableType(GenState *gen, Vtable *vtable) {
    // Name the vtable and the virtual reference type, and publish both, before
    // any slot is typed. A slot's type comes from its method's signature, which
    // may name a virtual reference to this same trait ('fn cmp(self: &, o: &<Self)'),
    // and that is the type being built here. Published, it is answered with a
    // named struct whose body is filled in below, as a struct that points to
    // itself is; unpublished, it would start this vtable again without end.
    // The virtual reference type takes the vtable's name, which LLVM uniquifies
    // with a suffix. It is a fat pointer:
    // - a pointer to the object (for now *u8 - which we will recast later)
    // - a pointer to the vtable
    char vtablename[2048];
    nameVtable(vtablename, vtable->trait);
    LLVMTypeRef vtableRef = LLVMStructCreateNamed(gen->context, vtablename);
    LLVMTypeRef vreffields[2];
    vreffields[0] = LLVMPointerType(LLVMInt8TypeInContext(gen->context), 0);
    vreffields[1] = LLVMPointerType(vtableRef, 0);
    LLVMTypeRef virtref = LLVMStructCreateNamed(gen->context, vtablename);
    LLVMStructSetBody(virtref, vreffields, 2, 0);
    vtable->llvmvtable = vtableRef;
    vtable->llvmreftype = virtref;

    // The trait's methods and fields, then the type record: one slot more
    uint32_t fieldcnt = vtable->methfld->used + 1;
    LLVMTypeRef *field_types = (LLVMTypeRef *)memAllocBlk(fieldcnt * sizeof(LLVMTypeRef));
    LLVMTypeRef *field_type_ptr = field_types;

    // Declare vtable's fields
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(vtable->methfld, cnt, nodesp)) {
        if ((*nodesp)->tag == FnDclTag)
            // A pointer to the method's function
            *field_type_ptr++ = LLVMPointerType(genlVtableSlotFnType(gen, (FnDclNode *)*nodesp), 0);
        else
            // All virtual fields are 32-bit offsets into the object
            *field_type_ptr++ = LLVMInt32TypeInContext(gen->context);
    }
    // A pointer to the implementer's type record, after every slot dispatch
    // and field access index, so none of theirs moves (vtblidx)
    *field_type_ptr++ = LLVMPointerTypeInContext(gen->context, 0);

    // Fill in the vtable type's body
    LLVMStructSetBody(vtableRef, field_types, fieldcnt, 0);
}

// Generate the fields for a struct and optionally add padding bytes
LLVMTypeRef genlStructFields(GenState *gen, LLVMTypeRef structype, StructNode *strnode, unsigned int padding) {
    // A type declared @opaque names no fields, so it stays an opaque LLVM struct
    // and may only be pointed at. Every other type here has a layout, including
    // a trait: a trait carries OpaqueType because it has no size as a *value*,
    // which is a different statement from having no fields. Its own fields are
    // known, and they are a prefix of every implementer's, which is what lets a
    // reference to a trait reach the fields the trait declares.
    if (strnode->flags & DeclaredOpaque)
        return structype;

    // Empty struct (void)
    uint32_t fieldcnt = strnode->fields.used;
    if (fieldcnt == 0 && padding == 0) {
        LLVMStructSetBody(structype, NULL, 0, 0);
        return structype;
    }

    // Add struct's fields (body) to type
    INode **nodesp;
    uint32_t cnt;
    LLVMTypeRef *field_types = (LLVMTypeRef *)memAllocBlk((fieldcnt + 2) * sizeof(LLVMTypeRef));
    LLVMTypeRef *field_type_ptr = field_types;
    for (nodelistFor(&strnode->fields, cnt, nodesp)) {
        *field_type_ptr++ = genlType(gen, ((FieldDclNode *)*nodesp)->vtype);
    }
    // A generator's frame follows its fields, the locals its body keeps across
    // a 'yield' (genlyield.c)
    LLVMTypeRef frame = genlGenFrameType(gen, strnode);
    if (frame) {
        *field_type_ptr++ = frame;
        ++fieldcnt;
    }
    if (padding > 0) {
        *field_type_ptr++ = LLVMArrayType(LLVMInt8TypeInContext(gen->context), padding);
        ++fieldcnt;
    }
    LLVMStructSetBody(structype, field_types, fieldcnt, 0);

    return structype;
}

// For a tagged enum (only do once, if needed):
// - Optimize optional references/pointers to use 0 for lack of pointer
//
// The discriminant's width is not decided here. It follows the largest tag VALUE
// rather than the variant count, which is not 'derived->used' once a tag value may
// be pinned, so type check settles it where the pinned values and any declared
// integer type are both known -- structSetTagWidth.
//
// Each enum decides this for its own set. An extension holds copies of its base's
// variants rather than the base's own declarations, so whatever it adds cannot
// change the base's answer: an Option-shaped base stays a bare pointer, and its
// extension, with a third variant for which there is no pointer to be, is tagged.
void genlSetupTaggedTrait(GenState *gen, StructNode *base) {
    // Set optimization flag if we have a nullable pointer variant types
    FieldDclNode *fld = structPointerField(base);
    if (fld) {
        // Yes, we have a nullable pointer, set flags to say so on trait & derived structs
        INode *fldtype = itypeGetTypeDcl(fld->vtype);
        base->flags |= NullablePtr;
        INode **nodesp;
        uint32_t cnt;
        base->llvmtype = genlType(gen, fldtype);
        for (nodesFor(base->derived, cnt, nodesp)) {
            (*nodesp)->flags |= NullablePtr;
            ((StructNode*)*nodesp)->llvmtype = base->llvmtype;
        }
    }
}

// A scalar a variant keeps at a byte offset of its own layout: what the enum's
// type may name there if no other variant keeps something else in those bytes
typedef struct {
    unsigned long long off;
    unsigned long long size;
    LLVMTypeRef type;       // the scalar, or NULL for bytes the enum must keep as bytes
} GenlEnumLeaf;

// The most leaves an enum's variants may have between them for the enum to
// be laid out in scalars; past this it stays bytes
#define GenlEnumMaxLeaves 64

// Add the scalars of a variant's type (nested structs flattened) to a list,
// each at its offset. An array, or any scalar but an integer, float or pointer,
// is kept as bytes. Returns 0 when the list is full.
static int genlEnumLeaves(GenState *gen, LLVMTypeRef type, unsigned long long base,
        GenlEnumLeaf *leaves, uint32_t *count) {
    if (!LLVMTypeIsSized(type))
        return 0;
    unsigned long long size = LLVMStoreSizeOfType(gen->datalayout, type);
    if (size == 0)
        return 1;
    LLVMTypeKind kind = LLVMGetTypeKind(type);
    if (kind == LLVMStructTypeKind) {
        unsigned fldcnt = LLVMCountStructElementTypes(type);
        for (unsigned fld = 0; fld < fldcnt; ++fld) {
            if (!genlEnumLeaves(gen, LLVMStructGetTypeAtIndex(type, fld),
                base + LLVMOffsetOfElement(gen->datalayout, type, fld), leaves, count))
                return 0;
        }
        return 1;
    }
    if (*count >= GenlEnumMaxLeaves)
        return 0;
    int scalar = kind == LLVMIntegerTypeKind || kind == LLVMFloatTypeKind
        || kind == LLVMDoubleTypeKind || kind == LLVMPointerTypeKind;
    leaves[*count].off = base;
    leaves[*count].size = size;
    leaves[*count].type = scalar ? type : NULL;
    ++*count;
    return 1;
}

// The members that cover a run of an enum's payload no one scalar names, from
// 'from' to 'to': integers each at its own natural alignment, none wider than
// 'word' bytes. An array of bytes is copied a byte at a time, since the
// optimizer takes an aggregate's load or store apart element by element, and a
// whole-word reload that follows waits on every one of those byte stores.
// Integers that cover every byte have no holes, so they carry whatever any
// variant keeps there. Returns the number of members written to 'out'.
static uint32_t genlEnumWords(GenState *gen, unsigned long long from, unsigned long long to,
        unsigned int word, LLVMTypeRef *out) {
    uint32_t added = 0;
    while (from < to) {
        unsigned int piece = word;
        while (piece > 1 && (from % piece != 0 || to - from < piece))
            piece /= 2;
        // The widest run together as one array; a narrower piece, leading up to
        // them or left over after them, stands alone
        unsigned long long count = piece == word ? (to - from) / piece : 1;
        LLVMTypeRef type = LLVMIntTypeInContext(gen->context, piece * 8);
        out[added++] = count > 1 ? LLVMArrayType(type, (unsigned int)count) : type;
        from += count * piece;
    }
    return added;
}

// The members that lay out an enum's payload, from 'ownend' to 'maxsize': a
// scalar where every variant that has anything in those bytes has that same
// scalar there, and integers no wider than 'word' ('genlEnumWords') everywhere
// else. The members are explicit through to the end, with no padding between
// them that a variant uses, because copying a first-class aggregate drops its
// type's padding.
//
// Bytes alone are what scalar replacement cannot see through: `Option[i64]`
// as fifteen bytes is broken into eight byte values and put back together at
// every copy, and a loop over such values is not vectorized. With the scalar
// named it travels as the one `i64`.
//
// Returns the number of members written to 'out', or 0 where no scalar is
// agreed, or the variants have too many to compare.
static uint32_t genlEnumPayload(GenState *gen, LLVMTypeRef *variants, uint32_t nvariants,
        unsigned long long ownend, unsigned long long maxsize, unsigned int word, LLVMTypeRef *out) {
    GenlEnumLeaf leaves[GenlEnumMaxLeaves];
    uint32_t first[256], count = 0;
    if (nvariants >= 256)
        return 0;
    for (uint32_t v = 0; v < nvariants; ++v) {
        first[v] = count;
        if (!genlEnumLeaves(gen, variants[v], 0, leaves, &count))
            return 0;
    }
    // A leaf is clean when no other variant keeps different bytes where it lies
    LLVMTypeRef types[GenlEnumMaxLeaves];
    unsigned long long offs[GenlEnumMaxLeaves], sizes[GenlEnumMaxLeaves];
    uint32_t nclean = 0;
    for (uint32_t v = 0; v < nvariants; ++v) {
        uint32_t end = v + 1 < nvariants ? first[v + 1] : count;
        for (uint32_t l = first[v]; l < end; ++l) {
            GenlEnumLeaf *leaf = &leaves[l];
            if (leaf->type == NULL || leaf->off < ownend)
                continue;
            int clean = 1;
            for (uint32_t m = 0; m < count && clean; ++m) {
                GenlEnumLeaf *other = &leaves[m];
                if (m >= first[v] && m < end)
                    continue;
                if (other->off < leaf->off + leaf->size && leaf->off < other->off + other->size
                    && (other->off != leaf->off || other->size != leaf->size || other->type != leaf->type))
                    clean = 0;
            }
            if (!clean)
                continue;
            int seen = 0;
            for (uint32_t c = 0; c < nclean; ++c)
                seen |= offs[c] == leaf->off;
            if (!seen) {
                offs[nclean] = leaf->off;
                sizes[nclean] = leaf->size;
                types[nclean++] = leaf->type;
            }
        }
    }
    if (nclean == 0)
        return 0;

    // In offset order, with what lies between
    uint32_t added = 0;
    unsigned long long cursor = ownend;
    for (;;) {
        uint32_t next = nclean;
        for (uint32_t c = 0; c < nclean; ++c) {
            if (offs[c] != (unsigned long long)-1 && offs[c] >= cursor && (next == nclean || offs[c] < offs[next]))
                next = c;
        }
        if (next == nclean)
            break;
        added += genlEnumWords(gen, cursor, offs[next], word, &out[added]);
        out[added++] = types[next];
        cursor = offs[next] + sizes[next];
        offs[next] = (unsigned long long)-1;
    }
    added += genlEnumWords(gen, cursor, maxsize, word, &out[added]);
    return added;
}

// Generate samesize trait and all its concrete types, padding as needed. Every
// variant is in exactly one enum's list -- an extension's are copies of its base's
// -- so each is padded to its own enum's largest, and an extension's added variant
// may be larger than anything its base holds.
void genlSameSizeTrait(GenState *gen, StructNode *base) {

    // Generate just "opaque" struct def for all concrete names (trait has already been done)
    // This way any recursive types in fields will be able to latch on to these typerefs, if needed
    // Later we will attach fields to the opaque struct defs
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(base->derived, cnt, nodesp)) {
        StructNode *strnode = (StructNode *)*nodesp;
        if (strnode->llvmtype == NULL)
            strnode->llvmtype = LLVMStructCreateNamed(gen->context, &strnode->namesym->namestr);
    }

    // Use throwaway types to determine the sizes of all concrete variants.
    // Remember the largest size, and the most strictly aligned field type of any
    // variant, which the enum's own type must be aligned to.
    unsigned long long maxsize = 0;
    unsigned int maxalign = 1;
    LLVMTypeRef maxaligntype = NULL;
    unsigned long long *sizes = (unsigned long long *)memAllocBlk(base->derived->used * sizeof(unsigned long long));
    unsigned long long *sizesp = sizes;
    LLVMTypeRef *throwaways = (LLVMTypeRef *)memAllocBlk(base->derived->used * sizeof(LLVMTypeRef));
    LLVMTypeRef *throwp = throwaways;
    for (nodesFor(base->derived, cnt, nodesp)) {
        StructNode *strnode = (StructNode *)*nodesp;
        LLVMTypeRef structype = LLVMStructCreateNamed(gen->context, "Throwaway");
        genlStructFields(gen, structype, strnode, 0);
        *throwp++ = structype;
        unsigned long long size = LLVMStoreSizeOfType(gen->datalayout, structype);
        *sizesp++ = size;
        if (size > maxsize)
            maxsize = size;
        unsigned int fldcnt = LLVMCountStructElementTypes(structype);
        unsigned int fld;
        for (fld = 0; fld < fldcnt; ++fld) {
            LLVMTypeRef fldtype = LLVMStructGetTypeAtIndex(structype, fld);
            unsigned int align = LLVMABIAlignmentOfType(gen->datalayout, fldtype);
            if (align > maxalign) {
                maxalign = align;
                maxaligntype = fldtype;
            }
        }
    }
    // Every variant is padded to one size, which must be a multiple of the most
    // strictly aligned variant's alignment. Otherwise a variant padded to the
    // largest's size is rounded up past it by its own alignment, and the variants
    // are not the same size after all.
    maxsize = (maxsize + maxalign - 1) / maxalign * maxalign;

    // Now add fields + padding for all variants, so all end up the same max size
    sizesp = sizes;
    for (nodesFor(base->derived, cnt, nodesp)) {
        StructNode *strnode = (StructNode *)*nodesp;
        unsigned long long size = *sizesp++;
        // Only a struct has a body to attach. A variant the nullable-pointer
        // layout gave a bare pointer to never reaches here, because genlType
        // answers before calling this.
        if (LLVMGetTypeKind(strnode->llvmtype) == LLVMStructTypeKind && LLVMIsOpaqueStruct(strnode->llvmtype))
            genlStructFields(gen, strnode->llvmtype, strnode, (unsigned int)(maxsize - size));
    }

    // The enum's own type: its own fields (the discriminant and any common fields,
    // which begin every variant at the same offsets), then the payload out to the
    // padded size, then, where nothing before it carries the strictest variant
    // alignment, a zero-length array that does.
    //
    // The enum is loaded, stored and passed as a first-class LLVM value, and LLVM
    // does not preserve a first-class aggregate's padding bytes. So its type may
    // have no padding where any variant has a field: copying a variant's fields
    // would leave another variant's field in a hole of that layout and lose it
    // (a bool at byte 1 beside a variant whose i32 starts at byte 4). Integers
    // that cover every byte have no holes, and they reinterpret nothing, where
    // another variant's scalar types would.
    uint32_t ownfields = base->fields.used;
    LLVMTypeRef *basetypes = (LLVMTypeRef *)memAllocBlk((ownfields + 8 * GenlEnumMaxLeaves + 8) * sizeof(LLVMTypeRef));
    uint32_t basecnt = 0;
    for (nodelistFor(&base->fields, cnt, nodesp))
        basetypes[basecnt++] = genlType(gen, ((FieldDclNode *)*nodesp)->vtype);
    unsigned long long ownend = 0;
    if (basecnt > 0) {
        LLVMTypeRef owntype = LLVMStructTypeInContext(gen->context, basetypes, basecnt, 0);
        ownend = LLVMOffsetOfElement(gen->datalayout, owntype, basecnt - 1)
            + LLVMStoreSizeOfType(gen->datalayout, basetypes[basecnt - 1]);
    }
    // On a GPU target the alignment is carried by the padding itself, as
    // bytes out to the strictest alignment and then integers of that size,
    // since a zero-length array is a runtime array to SPIR-V, which its
    // OpenCL form refuses outright. Integers have no holes either.
    unsigned long long wordstart = (ownend + maxalign - 1) / maxalign * maxalign;
    if (gen->opt->gpu && maxaligntype && maxalign <= 8 && maxsize > wordstart) {
        if (wordstart > ownend)
            basetypes[basecnt++] = LLVMArrayType(LLVMInt8TypeInContext(gen->context), (unsigned int)(wordstart - ownend));
        basetypes[basecnt++] = LLVMArrayType(LLVMIntTypeInContext(gen->context, maxalign * 8), (unsigned int)((maxsize - wordstart) / maxalign));
    }
    else if (maxsize > ownend) {
        // The payload, in the scalars every variant agrees on where there are any,
        // else in integers as wide as the strictest alignment allows, up to a
        // register's. A GPU target's payload that reaches here stays bytes
        unsigned int word = 1;
        while (!gen->opt->gpu && word < 8 && word * 2 <= maxalign
            && LLVMABIAlignmentOfType(gen->datalayout, LLVMIntTypeInContext(gen->context, word * 16)) <= maxalign)
            word *= 2;
        uint32_t paycnt = genlEnumPayload(gen, throwaways, base->derived->used, ownend, maxsize, word, &basetypes[basecnt]);
        if (paycnt > 0)
            basecnt += paycnt;
        else
            basecnt += genlEnumWords(gen, ownend, maxsize, word, &basetypes[basecnt]);
    }
    LLVMTypeRef sofar = LLVMStructTypeInContext(gen->context, basetypes, basecnt, 0);
    if (maxaligntype && LLVMABIAlignmentOfType(gen->datalayout, sofar) < maxalign)
        basetypes[basecnt++] = LLVMArrayType(maxaligntype, 0);
    LLVMStructSetBody(base->llvmtype, basetypes, basecnt, 0);
}

// Generate a struct with no fields (useful for void, etc.)
LLVMTypeRef genlEmptyStruct(GenState* gen) {
    LLVMTypeRef structype = LLVMStructCreateNamed(gen->context, "void");
    LLVMStructSetBody(structype, NULL, 0, 0);
    return structype;
}

// The pointees type generation reached, which genlType generates when the
// outermost type is done
static Nodes *genlPointees = NULL;

static void genlPointeeLater(INode *pointee) {
    if (genlPointees == NULL)
        genlPointees = newNodes(16);
    nodesAdd(&genlPointees, pointee);
}

// Lay out a 'unionc', a C-style union, as C does: every member at offset 0, the
// size the largest member's rounded to the largest alignment. The body is not the
// members' types, whose padding an aggregate copy would drop.
static LLVMTypeRef genlUnionc(GenState *gen, StructNode *strnode) {
    GenUnion *reg = (GenUnion *)memAllocBlk(sizeof(GenUnion));
    reg->llvmtype = strnode->llvmtype;
    reg->cnt = 0;
    reg->members = (LLVMTypeRef *)memAllocBlk((strnode->fields.used ? strnode->fields.used : 1) * sizeof(LLVMTypeRef));
    unsigned long long size = 0;
    unsigned align = 1;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&strnode->fields, cnt, nodesp)) {
        LLVMTypeRef member = genlType(gen, ((FieldDclNode*)*nodesp)->vtype);
        reg->members[reg->cnt++] = member;
        unsigned long long msize = LLVMABISizeOfType(gen->datalayout, member);
        unsigned malign = LLVMABIAlignmentOfType(gen->datalayout, member);
        if (msize > size)
            size = msize;
        if (malign > align)
            align = malign;
    }
    LLVMTypeRef body = LLVMArrayType2(LLVMIntTypeInContext(gen->context, align * 8), (size + align - 1) / align);
    LLVMStructSetBody(strnode->llvmtype, &body, 1, 0);
    reg->next = gen->unions;
    gen->unions = reg;
    return strnode->llvmtype;
}

// Generate a LLVMTypeRef from a basic type definition node
LLVMTypeRef _genlType(GenState *gen, char *name, INode *typ) {
    switch (typ->tag) {
    case IntNbrTag: case UintNbrTag:
    {
        switch (((NbrNode*)typ)->bits) {
        case 1: return LLVMInt1TypeInContext(gen->context);
        case 8: return LLVMInt8TypeInContext(gen->context);
        case 16: return LLVMInt16TypeInContext(gen->context);
        case 32: return LLVMInt32TypeInContext(gen->context);
        case 64: return LLVMInt64TypeInContext(gen->context);
        }
    }
    case FloatNbrTag:
    {
        switch (((NbrNode*)typ)->bits) {
        case 32: return LLVMFloatTypeInContext(gen->context);
        case 64: return LLVMDoubleTypeInContext(gen->context);
        }
    }

    case VoidTag:
        return gen->emptyStructType;

    // A pointer is 'ptr' whatever it points at, so its pointee is generated
    // later rather than here (genlType)
    case PtrTag:
        genlPointeeLater(((StarNode *)typ)->vtexp);
        return LLVMPointerTypeInContext(gen->context, 0);

    case RefTag:
        genlPointeeLater(((RefNode *)typ)->vtexp);
        // A reference to a body whose length it carries is fat, in every
        // region and for a borrow: the pointer, then the count of elements,
        // as a slice's is
        if (refIsFat((RefNode *)typ)) {
            LLVMTypeRef fattypes[2];
            fattypes[0] = LLVMPointerTypeInContext(gen->context, 0);
            fattypes[1] = _genlType(gen, "", (INode*)usizeType);
            return LLVMStructTypeInContext(gen->context, fattypes, 2, 0);
        }
        return LLVMPointerTypeInContext(gen->context, 0);

    case VirtRefTag:
    {
        RefNode *refnode = (RefNode*)typ;
        StructNode *trait = (StructNode*)itypeGetTypeDcl(refnode->vtexp);
        if (trait->vtable->llvmreftype == NULL)
            genlVtable(gen, trait->vtable);
        return trait->vtable->llvmreftype;
    }

    case ArrayRefTag:
    {
        LLVMTypeRef elemtypes[2];
        genlPointeeLater(((RefNode *)typ)->vtexp);
        elemtypes[0] = LLVMPointerTypeInContext(gen->context, 0);
        elemtypes[1] = _genlType(gen, "", (INode*)usizeType);
        return LLVMStructTypeInContext(gen->context, elemtypes, 2, 0);
    }

    case FnSigTag:
    {
        // Build typeref from function signature
        FnSigNode *fnsig = (FnSigNode*)typ;
        // A C-named function's, and a reference to one's, as the C ABI passes its values
        if (fnsig->ccall)
            return genlCAbiFnType(gen, fnsig);
        LLVMTypeRef *param_types = (LLVMTypeRef *)memAllocBlk(fnsig->parms->used * sizeof(LLVMTypeRef));
        LLVMTypeRef *parm = param_types;
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(fnsig->parms, cnt, nodesp)) {
            assert((*nodesp)->tag == VarDclTag);
            *parm++ = genlType(gen, ((IExpNode *)*nodesp)->vtype);
        }
        return LLVMFunctionType(genlType(gen, fnsig->rettype), param_types, fnsig->parms->used, 0);
    }

    case PermTag:
        // A guard's permission is its lock, in the header as the lock-managed
        // reference's allocation lays it out
        if (((PermNode *)typ)->lock)
            return genlType(gen, (INode *)((PermNode *)typ)->lock);
        return gen->emptyStructType;

    case StructTag:
    {
        StructNode *strnode = (StructNode *)typ;
        if (strnode->llvmtype)
            return strnode->llvmtype;

        // If this struct is (or has) a base trait, do special handling (if needed)       
        StructNode *base = structGetBaseTrait((StructNode*)typ);
        if (base && base->llvmtype == NULL) {
            if (base->flags & HasTagField) {
                genlSetupTaggedTrait(gen, base);
                // The nullable-pointer optimization has already given the base
                // and every variant the bare pointer as its LLVM type, and there
                // is deliberately no struct: a null pointer is the empty variant.
                // Take that answer rather than overwriting it below.
                if (base->flags & NullablePtr)
                    return strnode->llvmtype;
            }

            base->llvmtype = LLVMStructCreateNamed(gen->context, &base->namesym->namestr);
            if (base->flags & SameSize) {
                // This will gen trait + all its concrete variant types
                genlSameSizeTrait(gen, base);
                assert(strnode->llvmtype);
                return strnode->llvmtype;
            }
            genlStructFields(gen, base->llvmtype, base, 0);
        }

        strnode->llvmtype = LLVMStructCreateNamed(gen->context, &strnode->namesym->namestr);
        if (strnode->isunionc)
            return genlUnionc(gen, strnode);
        return genlStructFields(gen, strnode->llvmtype, strnode, 0);
    }

    case EnumTag:
    {
        switch (((EnumNode*)typ)->bytes) {
        case 1: return LLVMInt8TypeInContext(gen->context);
        case 2: return LLVMInt16TypeInContext(gen->context);
        case 4: return LLVMInt32TypeInContext(gen->context);
        case 8: return LLVMInt64TypeInContext(gen->context);
        }
    }

    case TTupleTag:
    {
        // Build struct typeref
        TupleNode *tuple = (TupleNode*)typ;
        INode **nodesp;
        uint32_t cnt;
        uint32_t propcount = tuple->elems->used;
        LLVMTypeRef *typerefs = (LLVMTypeRef *)memAllocBlk(propcount * sizeof(LLVMTypeRef));
        LLVMTypeRef *typerefp = typerefs;
        for (nodesFor(tuple->elems, cnt, nodesp)) {
            *typerefp++ = genlType(gen, *nodesp);
        }
        return LLVMStructTypeInContext(gen->context, typerefs, propcount, 0);
    }

    // A vector is LLVM's <N x T>. Its size and alignment are LLVM's: a vector
    // is aligned as its whole is (16 bytes for four floats), and one whose
    // lane count is not a power of two is padded up (three floats take 16)
    case VectorTag:
        return LLVMVectorType(genlType(gen, vectorElemType(typ)), (unsigned)vectorLanes(typ));

    // Build out (potentially) multi-dimensional array type
    case ArrayTag:
    {
        ArrayNode *anode = (ArrayNode*)typ;
        uint32_t cnt = anode->dimens->used;
        INode **nodesp = &nodesGet(anode->dimens, cnt - 1);
        LLVMTypeRef array = genlType(gen, arrayElemType((INode*)anode)); // Start with element type
        while (cnt--) {
            INode *dimnode = *nodesp--;
            assert(dimnode->tag == ULitTag);
            array = LLVMArrayType(array, (unsigned int)((ULitNode*)dimnode)->uintlit); // Build nested arrays from inside-out
        }
        return array;
    }

    case AliasDclTag:
        return genlType(gen, ((AliasDclNode *)typ)->target);

    default:
        errorUnreachable(typ, "a type code generation has no case for");
        return NULL;
    }
}

static LLVMTypeRef genlTypeNow(GenState *gen, INode *typ) {
    char *name = "";
    INode *dcltype = itypeGetTypeDcl(typ);
    if (isNamedNode(dcltype)) {
        // with vtype name use, we can memoize type value and give it a name
        INsTypeNode *dclnode = (INsTypeNode*)dcltype;
        if (dclnode->llvmtype)
            return dclnode->llvmtype;

        // Note: processing of a type's methods/functions happens elsewhere
        LLVMTypeRef typeref = dclnode->llvmtype = _genlType(gen, &inodeGetName(dcltype)->namestr, (INode*)dclnode);
        return typeref;
    }
    else if (dcltype->tag == RefTag || dcltype->tag == ArrayRefTag || dcltype->tag == VirtRefTag) {
        RefNode *reftype = (RefNode*)dcltype;
        if (reftype->typeinfo == NULL)
            return _genlType(gen, "", dcltype);
        if (reftype->typeinfo->llvmtyperef)
            return reftype->typeinfo->llvmtyperef;
        return reftype->typeinfo->llvmtyperef = _genlType(gen, "", dcltype);
    }
    else
        return _genlType(gen, "", dcltype);
}

// Generate a type value.
//
// A pointer's pointee is generated once the outermost type asked for is done,
// not in the middle of it. Generated there, a type that reaches itself through a
// reference -- A holds 'Uni[AState]', AState holds 'Option[A]' -- would reach
// A's struct while its body is still empty, and the enum sized there would
// measure its variant holding A as holding nothing. Every pointee is still
// generated before this returns to anything but type generation, which is what
// the enum layout's flags, read by expression generation, rely on.
LLVMTypeRef genlType(GenState *gen, INode *typ) {
    ++genlTypeDepth;
    LLVMTypeRef typeref = genlTypeNow(gen, typ);
    if (genlTypeDepth == 1 && genlPointees) {
        // Still counted as generating, so a pointee reached from these is
        // appended and taken by this same loop
        for (uint32_t i = 0; i < genlPointees->used; ++i)
            genlTypeNow(gen, nodesGet(genlPointees, i));
        genlPointees->used = 0;
    }
    // Then the vtables, which measure their implementers (genlVtable): every
    // struct body is filled in by now
    if (--genlTypeDepth == 0)
        genlVtablesNow(gen);
    return typeref;
}

// The Cone type a reference, pointer or slice points at
INode *genlPointee(INode *type) {
    INode *dcltype = itypeGetTypeDcl(type);
    switch (dcltype->tag) {
    case RefTag: case ArrayRefTag: case ArrayDerefTag: case VirtRefTag:
        return ((RefNode *)dcltype)->vtexp;
    case PtrTag:
        return ((StarNode *)dcltype)->vtexp;
    default:
        errorUnreachable(dcltype, "the pointee of a type that points at nothing");
        return NULL;
    }
}

// The LLVM type of the Cone type a reference, pointer or slice points at
LLVMTypeRef genlPointeeType(GenState *gen, INode *type) {
    return genlType(gen, genlPointee(type));
}

// Generate LLVM value corresponding to the size of a type
LLVMValueRef genlSizeof(GenState *gen, INode *vtype) {
    unsigned long long size = LLVMABISizeOfType(gen->datalayout, genlType(gen, vtype));
    return LLVMConstInt(genlType(gen, (INode*)usizeType), size, 0);
}

// Generate LLVM value corresponding to the alignment the target requires of a type
LLVMValueRef genlAlignof(GenState *gen, INode *vtype) {
    unsigned align = LLVMABIAlignmentOfType(gen->datalayout, genlType(gen, vtype));
    return LLVMConstInt(genlType(gen, (INode*)usizeType), align, 0);
}

// Generate unsigned integer whose bits are same size as a pointer
LLVMTypeRef genlUsize(GenState *gen) {
    return gen->opt->ptrsize == 32 ? LLVMInt32TypeInContext(gen->context) : LLVMInt64TypeInContext(gen->context);
}

// --layout: what the target lays out for each struct and enum of the modules this
// compile generates (and the instances it made of their generics): its size,
// alignment, each field's offset, and the bytes of padding between and after
// them. A type that is padded by a quarter of its size or more (and by four
// bytes or more) is marked PADDED: reordering its fields, or narrowing one, may
// shrink it. The report changes nothing about the layout. A type no code of the
// program lays out has no layout yet and is not listed.
#define LayoutPadPercent 25
#define LayoutPadBytes 4

static void genlLayoutOne(GenState *gen, StructNode *strnode, const char *modname) {
    LLVMTypeRef ty = strnode->llvmtype;
    if (ty == NULL || LLVMGetTypeKind(ty) != LLVMStructTypeKind || LLVMIsOpaqueStruct(ty)
        || (strnode->flags & (DeclaredOpaque | TraitType)))
        return;
    unsigned long long size = LLVMABISizeOfType(gen->datalayout, ty);
    unsigned align = LLVMABIAlignmentOfType(gen->datalayout, ty);
    unsigned elems = LLVMCountStructElementTypes(ty);
    LLVMTypeRef *etypes = (LLVMTypeRef*)memAllocBlk((elems + 1) * sizeof(LLVMTypeRef));
    LLVMGetStructElementTypes(ty, etypes);

    // What each LLVM element is: a field the reader wrote (named), a hidden one
    // (a tagged enum's payload), or the byte array that fills a variant out to
    // its enum's size, which is padding as far as this variant goes
    const char **fnames = (const char**)memAllocBlk((elems + 1) * sizeof(char*));
    for (unsigned i = 0; i < elems; ++i) {
        fnames[i] = NULL;
        INode **fp;
        uint32_t fcnt;
        for (nodelistFor(&strnode->fields, fcnt, fp)) {
            if (((FieldDclNode*)*fp)->index == i) {
                fnames[i] = &((FieldDclNode*)*fp)->namesym->namestr;
                break;
            }
        }
    }
    int variant = strnode->basetrait != NULL;
    unsigned fillers = (variant && elems > 0 && fnames[elems - 1] == NULL
        && LLVMGetTypeKind(etypes[elems - 1]) == LLVMArrayTypeKind) ? 1 : 0;

    // Padding is every byte no field covers: before each field, and after the last
    unsigned long long padding = 0, end = 0;
    for (unsigned i = 0; i < elems; ++i) {
        unsigned long long off = LLVMOffsetOfElement(gen->datalayout, ty, i);
        unsigned long long fsize = LLVMABISizeOfType(gen->datalayout, etypes[i]);
        padding += off - end;
        if (i + fillers >= elems)
            padding += fsize;
        end = off + fsize;
    }
    padding += size - end;
    int flagged = !variant && padding >=LayoutPadBytes && padding * 100 >= size * LayoutPadPercent;

    char spelled[256];
    propagateSpell(spelled, sizeof(spelled), (INode*)strnode);
    char owner[256];
    owner[0] = '\0';
    if (variant && isTypeNode(strnode->basetrait))
        propagateSpell(owner, sizeof(owner), strnode->basetrait);
    printf("%s.%s%s%s%s: size %llu, align %u, padding %llu%s\n", modname, owner, owner[0] ? "." : "", spelled,
        (strnode->flags & EnumType) ? " (enum)" : "", size, align, padding, flagged ? " PADDED" : "");
    end = 0;
    for (unsigned i = 0; i < elems; ++i) {
        unsigned long long off = LLVMOffsetOfElement(gen->datalayout, ty, i);
        unsigned long long fsize = LLVMABISizeOfType(gen->datalayout, etypes[i]);
        if (off > end)
            printf("    %llu padding\n", off - end);
        if (i + fillers >= elems)
            printf("  +%llu %llu padding (fills out the enum's size)\n", off, fsize);
        else
            printf("  +%llu %s, %llu bytes\n", off, fnames[i] ? fnames[i] : "(hidden)", fsize);
        end = off + fsize;
    }
    if (size > end)
        printf("    %llu padding\n", size - end);
}

static void genlLayoutNode(GenState *gen, INode *node, const char *modname) {
    if (node->tag != StructTag)
        return;
    StructNode *strnode = (StructNode*)node;
    if (strnode->genericinfo) {
        Nodes *memonodes = strnode->genericinfo->memonodes;
        if (memonodes == NULL)
            return;
        uint32_t cnt;
        INode **nodesp;
        for (nodesFor(memonodes, cnt, nodesp)) {
            ++nodesp; --cnt;  // memonodes holds pairs: the call, then what it instantiated
            genlLayoutNode(gen, *nodesp, modname);
        }
        return;
    }
    genlLayoutOne(gen, strnode, modname);
    // An enum's variants are structs of their own, whose layout a variant's value has
    if (strnode->flags & EnumType) {
        uint32_t copies = structEnumCopyCount(strnode);
        for (uint32_t pos = 0; pos < copies; ++pos)
            genlLayoutNode(gen, nodesGet(strnode->derived, pos), modname);
    }
}

void genlLayoutReport(GenState *gen, ProgramNode *pgm) {
    uint32_t cnt;
    INode **nodesp;
    for (nodesFor(pgm->modules, cnt, nodesp)) {
        ModuleNode *mod = (ModuleNode*)*nodesp;
        if (modIsTemplate(mod) || !(mod->flags & FlagGenMod))
            continue;
        // core's own types are the language's, not the program's
        if (strcmp(&mod->namesym->namestr, "core") == 0)
            continue;
        uint32_t icnt;
        INode **inodesp;
        for (nodesFor(mod->nodes, icnt, inodesp))
            genlLayoutNode(gen, *inodesp, &mod->namesym->namestr);
    }
}
