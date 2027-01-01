/** Code generation via LLVM
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir/ir.h"
#include "../ir/flowloan.h"
#include "../parser/lexer.h"
#include "../shared/error.h"
#include "../shared/timer.h"
#include "../coneopts.h"
#include "../ir/nametbl.h"
#include "../shared/fileio.h"
#include "genllvm.h"

#include <llvm-c/Target.h>
#include <llvm-c/Analysis.h>
#include <llvm-c/BitWriter.h>
#include <llvm-c/Comdat.h>
#include <llvm-c/ErrorHandling.h>
#include <llvm-c/Support.h>
#include <llvm-c/Transforms/PassBuilder.h>

#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <string.h>

#ifdef _WIN32
#define asmext "asm"
#define objext "obj"
#else
#define asmext "s"
#define objext "o"
#endif

// May a parameter passed as a pointer be read where its caller's storage is,
// rather than copied into the parameter's own slot (generation.md, "Lending a
// place to a call")? Only one its body cannot change and never borrows, so
// that nothing writes through the pointer and nothing keeps it: its binding
// is not 'var', flow saw no borrow of it, nothing finalizes its type and it
// holds no traced reference (both of which take its slot's address); not in
// a split method, whose parameters outlive its first half's call; not for a
// C-named function, which keeps C's ABI
static int genlParmInPlace(GenState *gen, FnDclNode *fndcl, VarDclNode *var) {
    if (gen->opt->gpu || gen->seams || genlIsCAbiFn(fndcl))
        return 0;
    if (!(var->flowlend & VarLendSeen) || (var->flowlend & VarLendBorrowed))
        return 0;
    if (var->perm == NULL || (permGetFlags(var->perm) & MayWrite))
        return 0;
    if (itypeNeedsFinal(var->vtype) || itypeHoldsTraced(var->vtype))
        return 0;
    return genlAggPassesByPtr(gen, genlType(gen, var->vtype));
}

// Generate parameter variable of the function 'fndcl' being generated
void genlParmVar(GenState *gen, FnDclNode *fndcl, VarDclNode *var, unsigned argno) {
    assert(var->tag == VarDclTag);
    // We always alloca in case variable is mutable or we want to take address of its value
    var->llvmvar = genlAlloca(gen, genlType(gen, var->vtype), &var->namesym->namestr);
    genlRootNote(gen, var->llvmvar, var->vtype);
    LLVMValueRef store = LLVMBuildStore(gen->builder, genlFnDclParm(gen, fndcl, var), var->llvmvar);
    // (A generator's step is left out: genlGenBegin may move a variable of its into the frame)
    int inplace = genlParmInPlace(gen, fndcl, var);
    int declared = 0;
    if (!yieldAny() || yieldGenOf(fndcl) == NULL)
        // In place, a debug build declares the parameter through a slot holding the incoming
        // pointer (genlAggParmInPlace makes it), since the pointer's register does not last
        declared = genlDiVarIn(gen, var, var->llvmvar, argno, inplace && !gen->opt->release);
    // The slot is then the pointer the parameter is passed as (genlAggCopies)
    if (inplace) {
        genlMark(gen, store, GenlParmHomeMark);
        if (declared && !gen->opt->release)
            genlMark(gen, store, GenlParmSlotMark);
    }
    genlDropFlagBegin(gen, var, DropFlagWhole);
}

// Put a generated global in a COMDAT of its own, named for the symbol itself.
// A COFF section is otherwise all-or-nothing: without this, every function an
// object file defines ships in the executable, whether or not the program can
// reach it. With it, the linker discards the unreachable ones (/OPT:REF), and
// transitively their callees too. Only a definition may lead a COMDAT, so this
// belongs with generating the body, not with generating the name: an imported
// module's functions have bodies in the IR but are only declarations here.
//
// The selection kind says what the linker does when two object files both
// supply the symbol. Merging is what a generic instantiation needs and what
// nothing else wants: 'any' silently keeps one copy, which for every other
// symbol would turn a duplicate definition from a link error into a coin toss.
// So it follows the linkage the caller already chose.
void genlComdat(GenState *gen, LLVMValueRef global) {
    if (gen->comdats == ComdatNone)
        return;

    size_t namelen;
    const char *name = LLVMGetValueName2(global, &namelen);
    assert(namelen > 0 && "a COMDAT is named for its symbol, so the symbol needs a name");
    LLVMLinkage linkage = LLVMGetLinkage(global);
    int mergeable = linkage == LLVMLinkOnceAnyLinkage || linkage == LLVMLinkOnceODRLinkage
                 || linkage == LLVMWeakAnyLinkage || linkage == LLVMWeakODRLinkage;

    LLVMComdatRef comdat = LLVMGetOrInsertComdat(gen->module, name);
    LLVMSetComdatSelectionKind(comdat,
        (mergeable || gen->comdats == ComdatMergeOnly)?
            LLVMAnyComdatSelectionKind : LLVMNoDeduplicateComdatSelectionKind);
    LLVMSetComdat(global, comdat);
}

// Whether a linkage keeps a symbol to its own module
static int genlIsLocalLinkage(LLVMLinkage linkage) {
    return linkage == LLVMInternalLinkage || linkage == LLVMPrivateLinkage;
}

// An anonymous 'fn' literal is lifted to module scope with no name at all.
// Give it one that is private to this object file. It needs a name to lead a
// COMDAT, and it needs private linkage because nothing outside this object can
// refer to it: left public, the name LLVM's mangler invents is one that every
// other object file would invent too, and the two would collide.
static void genlNameAnonFn(GenState *gen, LLVMValueRef fn) {
    size_t namelen;
    LLVMGetValueName2(fn, &namelen);
    if (namelen > 0)
        return;
    LLVMSetValueName2(fn, "anon", 4);   // LLVM appends a suffix to keep it unique
    LLVMSetLinkage(fn, LLVMInternalLinkage);
}

// The symbol the program's own 'main' has once the compiler builds the C entry
// (genlEntry) that is called 'main' and calls it
#define EntryMainSymbol "cone.main"

// Whether a function is a 'main' returning nothing. The C runtime that calls
// 'main' takes its return as the process's exit status, so such a 'main' is
// generated returning i32, and each of its returns returns 0 (genlReturn). The
// program's own 'main' behind the constructed entry is the same, under its
// other symbol.
int genlIsVoidMain(FnDclNode *fnnode, const char *symbol) {
    return (strcmp(symbol, "main") == 0 || strcmp(symbol, EntryMainSymbol) == 0)
        && itypeGetTypeDcl(((FnSigNode*)fnnode->vtype)->rettype)->tag == VoidTag;
}

// Whether a function is the program's own 'main', the one the constructed entry
// calls: the bare 'main' of an executable's root, taking nothing or the two
// arguments C's does. A C-named 'main' is its own entry, a library has no entry
// of ours, and a WebAssembly or GPU module's entries are exports.
static int genlIsEntryMain(GenState *gen, FnDclNode *fnnode, const char *symbol) {
    if (strcmp(symbol, "main") != 0 || gen->opt->library || gen->opt->wasm || gen->opt->gpu)
        return 0;
    if (inodeGetDclInfo((INode*)fnnode)->facts & DclCName)
        return 0;
    if (fnnode->value == NULL || fnnode->value->tag != BlockTag || fnnode->vtype->tag != FnSigTag)
        return 0;
    uint32_t parmcnt = ((FnSigNode*)fnnode->vtype)->parms->used;
    return parmcnt == 0 || parmcnt == 2;
}

// The program's 'main' that takes arguments takes C's: an i32 and a **u8
// (manual, mod-globals.html, "When every module's initializer and finalizer
// run"). The entry passes argc and argv through, so any other types would make
// it call 'main' with the wrong ones. Reports and answers 0 when they differ.
static int genlEntryMainParmsOk(FnDclNode *fnnode) {
    Nodes *parms = ((FnSigNode*)fnnode->vtype)->parms;
    if (parms->used != 2)
        return 1;
    INode *argc = itypeGetTypeDcl(((IExpNode*)nodesGet(parms, 0))->vtype);
    INode *argv = itypeGetTypeDcl(((IExpNode*)nodesGet(parms, 1))->vtype);
    int argvok = argv->tag == PtrTag;
    if (argvok) {
        INode *inner = itypeGetTypeDcl(((StarNode*)argv)->vtexp);
        argvok = inner->tag == PtrTag
            && itypeGetTypeDcl(((StarNode*)inner)->vtexp) == (INode*)u8Type;
    }
    if (argc == (INode*)i32Type && argvok)
        return 1;
    errorMsgNode(nodesGet(parms, argc == (INode*)i32Type ? 1 : 0), ErrorInvType,
        "The program's `main` takes nothing, or C's arguments: an `i32` and a `**u8`.");
    return 0;
}

// The program's 'main' returns an integer, nothing, or a Result (manual,
// mod-globals.html): the entry takes the return as the exit status. Reports
// and answers 0 for any other type, which was accepted and exited 0.
static int genlEntryMainReturnOk(FnDclNode *fnnode) {
    INode *rettexp = ((FnSigNode*)fnnode->vtype)->rettype;
    INode *ret = itypeGetTypeDcl(rettexp);
    if (ret->tag == VoidTag
        || ((ret->tag == IntNbrTag || ret->tag == UintNbrTag) && ret != (INode*)boolType)
        || propagateMainEntry(fnnode) != NULL)
        return 1;
    errorMsgNode(rettexp, ErrorInvType,
        "The program's `main` returns an integer, nothing, or a `Result`.");
    return 0;
}

static void genlBorrowDeref(GenState *gen, FnDclNode *fnnode);

// The size of a function just generated, in LLVM instructions, before any
// optimisation: the compiler's estimate of what inlining it would cost. Counted
// from the body, the one place its size is known before LLVM reshapes it.
static unsigned genlFnSize(LLVMValueRef fn) {
    unsigned size = 0;
    for (LLVMBasicBlockRef block = LLVMGetFirstBasicBlock(fn); block; block = LLVMGetNextBasicBlock(block))
        for (LLVMValueRef inst = LLVMGetFirstInstruction(block); inst; inst = LLVMGetNextInstruction(inst))
            ++size;
    return size;
}

// Whether a shared generic instance, now generated, is this object's own copy.
// A release program (no library, whose instances other objects might link
// against) in a described build shares an instance across its objects only so
// that it exists once. That costs more than the copies: kept shared, LLVM
// leaves a function out of line, so each use calls out, spills what it passes,
// and loses its constants (drop glue taken out of line was a 2.6x loss on one
// benchmark), and it cannot specialise a large one on the function pointer
// every caller passes (the sort's comparator was called for every comparison).
// Debug code keeps one copy, which compiles faster and keeps a breakpoint in
// one place. Only a function is decided here, and by default every one of a
// program is its own (opt->privateinst caps the size): a generic's static, and a
// vtable, stay shared whatever their size, as address identity requires.
static int genlInstanceIsPrivate(GenState *gen, FnDclNode *fnnode, LLVMValueRef fn) {
    ConeOptions *opt = gen->opt;
    if (!opt->release || opt->library || !opt->described || opt->privateinst == 0
        || opt->wasm || opt->gpu)
        return 0;
    if (LLVMGetLinkage(fn) != LLVMLinkOnceODRLinkage)
        return 0;
    // A split method is several functions, one the others call by address
    if (gen->seams != NULL || fnDclIsCompute(fnnode))
        return 0;
    return genlFnSize(fn) <= (unsigned)opt->privateinst;
}

// Generate a function
void genlFn(GenState *gen, FnDclNode *fnnode) {
    // Only a concrete declaration has an implementation. An overload name is a
    // namespace binding that selection replaces long before generation.
    assert(fnnode->tag == FnDclTag && "Only a concrete function/method is generated");
    if ((fnnode->flags & FlagInline) || fnnode->value->tag == IntrinsicTag)
        return;

    genlNameAnonFn(gen, fnnode->llvmvar);
    // Its COMDAT waits for the body: its size decides whether it is shared
    genlBorrowDeref(gen, fnnode);

    LLVMValueRef svfn = gen->fn;
    LLVMBuilderRef svbuilder = gen->builder;
    LLVMValueRef svallocaPoint = gen->allocaPoint;
    INode *svfnblock = gen->fnblock;
    FnDclNode *svfndcl = gen->fndcl;
    int svexitzero = gen->exitzero;
    LLVMBasicBlockRef svunreached = gen->unreached;
    GenRoots svroots;
    genlRootsSave(gen, &svroots);
    // A function generated while another is -- a drop asked for by a death --
    // finalizes only the temporaries it makes itself
    uint32_t svtempbase = gen->tempbase;
    gen->tempbase = gen->tempcnt;
    // ... and one is not inside an inline function's expansion
    int svinlinedepth = gen->inlinedepth;
    gen->inlinedepth = 0;
    // A split method is generated here as its first half, which ends at each
    // seam (genlawait.c); its second halves after it
    Nodes *svseams = gen->seams;
    AwaitNode *svresumeat = gen->resumeat;
    uint32_t svflightbase = gen->flightbase;
    gen->seams = awaitSplitOf(fnnode);
    gen->resumeat = NULL;
    gen->flightbase = gen->flightcnt;
    // A function generated inside a parallel each's piece is not part of it
    GenParBody *svparbody = gen->parbody;
    gen->parbody = NULL;
    // A generator's 'next' (genlyield.c) is generated whole, entered through a
    // switch on its state; set aside around any function generated within it
    GenInfo *svgenstep = gen->genstep;
    LLVMValueRef svgenself = gen->genself;
    LLVMValueRef svgenswitch = gen->genswitch;
    LLVMBasicBlockRef svgendone = gen->gendone;

    FnSigNode *fnsig = (FnSigNode*)fnnode->vtype;
    assert(fnnode->value->tag == BlockTag);
    gen->fn = fnnode->llvmvar;
    // '@target("...")': this function alone may use those CPU features. LLVM then
    // refuses to inline it into a caller without them. The names are x86's, so
    // on another target there is nothing to say
    if (fnnode->target && fnnode->target[0] && !gen->opt->gpu && !gen->opt->wasm
        && (strncmp(gen->opt->triple, "x86_64", 6) == 0 || strncmp(gen->opt->triple, "i386", 4) == 0
            || strncmp(gen->opt->triple, "i686", 4) == 0 || strncmp(gen->opt->triple, "amd64", 5) == 0))
        LLVMAddAttributeAtIndex(fnnode->llvmvar, LLVMAttributeFunctionIndex,
            LLVMCreateStringAttribute(gen->context, "target-features", 15, fnnode->target, (unsigned)strlen(fnnode->target)));
    gen->fnblock = fnnode->value;
    gen->fndcl = fnnode;
    size_t namelen;
    gen->exitzero = genlIsVoidMain(fnnode, LLVMGetValueName2(fnnode->llvmvar, &namelen));

    // Attach block and builder to function
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "entry");
    gen->builder = LLVMCreateBuilderInContext(gen->context);
    LLVMPositionBuilderAtEnd(gen->builder, entry);

    // Create our alloca insert point by generating a dummy instruction.
    // It will be erased after generating all LLVM IR code for the function
    LLVMValueRef allocaPoint = LLVMBuildAlloca(gen->builder, LLVMInt32TypeInContext(gen->context), "alloca_point");
    gen->allocaPoint = allocaPoint;

	// Generate LLVMValueRef's for all parameters, so we can use them as local vars in code
    uint32_t cnt;
    INode **nodesp;
    unsigned argno = 0;
    for (nodesFor(fnsig->parms, cnt, nodesp))
        genlParmVar(gen, fnnode, (VarDclNode*)*nodesp, ++argno);
    genlGenBegin(gen, fnnode);

    // Generate the function's code (always a block). A drop the compiler gave
    // a type is built here, from the type's layout: an enum's block is empty,
    // and a struct's holds only its 'final' calls.
    if (structIsGeneratedDropFn((INode*)fnnode))
        genlTypeDrop(gen, fnnode);
    else {
        genlBlock(gen, (BlockNode *)fnnode->value);
        genlGenEnd(gen);
    }

    // A function holding traced references links its frame of them
    genlRootFrame(gen);

	// erase temporary dummy alloca inserted earlier
    if (LLVMGetInstructionParent(allocaPoint))
        LLVMInstructionEraseFromParent(allocaPoint);

    if (genlInstanceIsPrivate(gen, fnnode, fnnode->llvmvar))
        LLVMSetLinkage(fnnode->llvmvar, LLVMInternalLinkage);
    genlComdat(gen, fnnode->llvmvar);

    LLVMDisposeBuilder(gen->builder);

    gen->builder = svbuilder;
    gen->fn = svfn;
    gen->allocaPoint = svallocaPoint;
    gen->fnblock = svfnblock;
    gen->fndcl = svfndcl;
    gen->exitzero = svexitzero;
    gen->unreached = svunreached;
    gen->tempcnt = gen->tempbase;
    gen->tempbase = svtempbase;
    gen->inlinedepth = svinlinedepth;
    genlRootsRestore(gen, &svroots);
    int split = gen->seams != NULL;
    gen->seams = svseams;
    gen->resumeat = svresumeat;
    gen->genstep = svgenstep;
    gen->genself = svgenself;
    gen->genswitch = svgenswitch;
    gen->gendone = svgendone;
    gen->flightcnt = gen->flightbase;
    gen->flightbase = svflightbase;
    gen->parbody = svparbody;

    // A split method's second halves, one for each seam
    if (split)
        genlSplitHalves(gen, fnnode);

    // A compute entry point is a kernel on a GPU target, made beside it
    if (fnDclIsCompute(fnnode))
        genlComputeEntry(gen, fnnode);
}

// Insert every alloca before the allocaPoint in the function's entry block.
// Why? To improve LLVM optimization of SRoA and mem2reg, all allocas
// should be located in the function's entry block before the first call.
// Positioning before an instruction also takes that instruction's debug
// location, and the allocaPoint has none, so the builder's is put back after:
// without it, the next call in a function with debug info has no location,
// which the verifier refuses of a call that could be inlined.
LLVMValueRef genlAlloca(GenState *gen, LLVMTypeRef type, const char *name) {
    LLVMBasicBlockRef current_block = LLVMGetInsertBlock(gen->builder);
    LLVMMetadataRef debugloc = LLVMGetCurrentDebugLocation2(gen->builder);
    LLVMPositionBuilderBefore(gen->builder, gen->allocaPoint);
    LLVMValueRef alloca = LLVMBuildAlloca(gen->builder, type, name);
    LLVMPositionBuilderAtEnd(gen->builder, current_block);
    LLVMSetCurrentDebugLocation2(gen->builder, debugloc);
    return alloca;
}

// ---- Roots: the shadow stack ------------------------------------------------
//
// Every function holding a traced reference on its stack links a frame of them
// into one chain, the head of which is conestd's 'cone_gcframes', a thread-local
// (each thread links its own), so that a collector can find every live one of its
// thread (mem.traceRoots, conestd's 'cone_traceRoots'). A root is a stack slot
// whose type holds a traced
// reference: a local's or a parameter's (its alloca), or a birth's -- a slot
// of its own for each site that makes such a value outside any local, stored
// as soon as the value exists, so that no collection can find it only in a
// register. The frame is
//
//   { ptr prev, ptr map, [n x ptr] slot }
//
// each 'slot' the address of a root, and the map a private constant,
//
//   cone.roots.<k> = { usize n, [n x ptr] rec }
//
// each 'rec' the type record of the root at the same position, whose trace
// hands what the slot holds to 'mark'. A function with no root has no frame
// and generates exactly what it did before roots existed. A type holding only
// actor-local references (an ActorGc's) is no root: the actor's collector finds
// them from the state and the parked records (itypeHoldsRooted).

void genlRootNote(GenState *gen, LLVMValueRef slot, INode *vtype) {
    if (!itypeHoldsRooted(vtype))
        return;
    GenRoots *roots = &gen->roots;
    if (roots->cnt == roots->max) {
        uint32_t newmax = roots->max ? roots->max * 2 : 8;
        LLVMValueRef *slots = (LLVMValueRef *)memAllocBlk(newmax * sizeof(LLVMValueRef));
        INode **types = (INode **)memAllocBlk(newmax * sizeof(INode *));
        if (roots->cnt) {
            memcpy(slots, roots->slots, roots->cnt * sizeof(LLVMValueRef));
            memcpy(types, roots->types, roots->cnt * sizeof(INode *));
        }
        roots->slots = slots;
        roots->types = types;
        roots->max = newmax;
    }
    roots->slots[roots->cnt] = slot;
    roots->types[roots->cnt++] = vtype;
}

// One slot per site: a site run again (in a loop) overwrites what it stored
// last time, and what it stored stays rooted until then or the return
void genlRootBirth(GenState *gen, LLVMValueRef val, INode *vtype) {
    if (!itypeHoldsRooted(vtype))
        return;
    LLVMValueRef slot = genlAlloca(gen, genlType(gen, vtype), "birth");
    genlRootNote(gen, slot, vtype);
    LLVMBuildStore(gen->builder, val, slot);
}

void genlRootsSave(GenState *gen, GenRoots *saved) {
    *saved = gen->roots;
    memset(&gen->roots, 0, sizeof(GenRoots));
}

void genlRootsRestore(GenState *gen, GenRoots *saved) {
    gen->roots = *saved;
}

// The head of the chain of frames, defined by conestd; a declaration here
static LLVMValueRef genlRootChain(GenState *gen) {
    LLVMValueRef chain = LLVMGetNamedGlobal(gen->module, "cone_gcframes");
    if (chain == NULL) {
        chain = LLVMAddGlobal(gen->module, LLVMPointerTypeInContext(gen->context, 0), "cone_gcframes");
        LLVMSetThreadLocal(chain, 1);
    }
    return chain;
}

// Build the frame of the function whose body was just generated, where it has
// any root. The push goes at the top of the entry block, before anything the
// body does: zero every root (a collection can come before a local is
// assigned), store each root's address and the map into the frame, link it at
// the head of the chain. The pop goes before every 'ret', found by scanning
// every block's terminator rather than trusting the return sites: a 'return'
// anywhere, from inside loops and nested blocks, and the function's end, all
// leave through one of them. 'break' and 'continue' stay in the function and
// need none. A panic aborts, so nothing unwinds past a pop.
void genlRootFrame(GenState *gen) {
    GenRoots *roots = &gen->roots;
    if (roots->cnt == 0)
        return;
    StructNode *recnode = typeRecordStruct();
    if (recnode == NULL)
        errorExit(ExitGen, "Internal error: a function holds traced references, and core declares no 'mem.typeRecord' whose TypeRecord its roots' map could hold");

    LLVMContextRef context = gen->context;
    LLVMTypeRef ptrtype = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef usize = genlUsize(gen);
    LLVMTypeRef i32 = LLVMInt32TypeInContext(context);
    uint32_t n = roots->cnt;

    // The map: the count, then each root's type record, in slot order. A
    // record may generate its trace, a function of its own, which sets these
    // roots aside and back around itself.
    LLVMValueRef *recs = (LLVMValueRef *)memAllocBlk(n * sizeof(LLVMValueRef));
    for (uint32_t i = 0; i < n; ++i)
        recs[i] = genlTypeRecordOf(gen, roots->types[i], recnode);
    LLVMTypeRef maptypes[2] = { usize, LLVMArrayType2(ptrtype, n) };
    LLVMTypeRef maptype = LLVMStructTypeInContext(context, maptypes, 2, 0);
    char name[32];
    sprintf(name, "cone.roots.%u", gen->rootmaps++);
    LLVMValueRef map = LLVMAddGlobal(gen->module, maptype, name);
    LLVMSetGlobalConstant(map, 1);
    LLVMSetLinkage(map, LLVMPrivateLinkage);
    LLVMValueRef mapvals[2] = { LLVMConstInt(usize, n, 0), LLVMConstArray2(ptrtype, recs, n) };
    LLVMSetInitializer(map, LLVMConstStructInContext(context, mapvals, 2, 0));

    LLVMTypeRef frametypes[3] = { ptrtype, ptrtype, LLVMArrayType2(ptrtype, n) };
    LLVMTypeRef frametype = LLVMStructTypeInContext(context, frametypes, 3, 0);
    LLVMValueRef frame = genlAlloca(gen, frametype, "gcframe");
    LLVMValueRef chain = genlRootChain(gen);

    // The push, after the entry block's allocas and before its first
    // instruction that is not one
    LLVMValueRef first = LLVMGetNextInstruction(gen->allocaPoint);
    if (first)
        LLVMPositionBuilderBefore(gen->builder, first);
    else
        LLVMPositionBuilderAtEnd(gen->builder, LLVMGetInstructionParent(gen->allocaPoint));
    for (uint32_t i = 0; i < n; ++i)
        LLVMBuildStore(gen->builder, LLVMConstNull(genlType(gen, roots->types[i])), roots->slots[i]);
    for (uint32_t i = 0; i < n; ++i) {
        LLVMValueRef index[3] = { LLVMConstInt(i32, 0, 0), LLVMConstInt(i32, 2, 0), LLVMConstInt(i32, i, 0) };
        LLVMBuildStore(gen->builder, roots->slots[i], LLVMBuildInBoundsGEP2(gen->builder, frametype, frame, index, 3, "gcslot"));
    }
    LLVMBuildStore(gen->builder, map, LLVMBuildStructGEP2(gen->builder, frametype, frame, 1, "gcmap"));
    LLVMValueRef prev = LLVMBuildLoad2(gen->builder, ptrtype, chain, "gcprev");
    LLVMBuildStore(gen->builder, prev, LLVMBuildStructGEP2(gen->builder, frametype, frame, 0, "gcprevat"));
    LLVMBuildStore(gen->builder, frame, chain);

    // The pop, before every return: the previous frame is the head again
    for (LLVMBasicBlockRef block = LLVMGetFirstBasicBlock(gen->fn); block; block = LLVMGetNextBasicBlock(block)) {
        LLVMValueRef term = LLVMGetBasicBlockTerminator(block);
        if (term == NULL || LLVMGetInstructionOpcode(term) != LLVMRet)
            continue;
        LLVMPositionBuilderBefore(gen->builder, term);
        LLVMBuildStore(gen->builder, prev, chain);
    }
}

// Whether a global's storage is a string literal's text plus a NUL: a global
// of a byte array type (slitCoerce) given a literal. Such a global is not a
// copy of the literal: its storage is the initialized data, so like the
// literal's own it is one byte longer than its type, and its llvmvar is its
// address recast to a pointer to that type. A global given a literal as the
// '&imm str' it is holds that reference instead.
static int genlGloVarHasNul(VarDclNode *glovar) {
    return !(glovar->dclinfo.facts & DclExternal) && glovar->value && glovar->value->tag == StringLitTag
        && itypeGetTypeDcl(((SLitNode*)glovar->value)->vtype)->tag == ArrayTag;
}

// The LLVM global itself behind a global variable's llvmvar, which is a
// recast of it when the global carries a NUL. Under opaque pointers that
// recast folds away, and llvmvar is the global.
static LLVMValueRef genlGloVarGlobal(VarDclNode *glovar) {
    return LLVMIsAGlobalVariable(glovar->llvmvar) ? glovar->llvmvar : LLVMGetOperand(glovar->llvmvar, 0);
}

// Whether an immutable global's storage may be a constant, which LLVM may
// place in read-only memory and whose loads it may assume never change. Only
// what the object file initializes itself: a global without an initial value
// is assigned by its module's 'init', at run time, and an 'extern' one's value
// is another object's. Nor one whose type has a drop function, which stays in
// writable storage (nothing finalizes it, module.md). Nor a thread-local, whose
// storage is each thread's own block, which no read-only section holds (the
// parser refuses a 'let' one, and this keeps the rule where the flag is set).
// Nor one holding an atomic value, which atomic operations change even
// through 'imm' [Jon 26 Sep]: a write to read-only memory would fault, and
// every read of a constant could be folded to its initial value.
static int genlGloVarIsConstant(VarDclNode *glovar) {
    return permIsSame(glovar->perm, (INode*)immPerm) && glovar->value != NULL
        && !(glovar->dclinfo.facts & (DclExternal | DclThreadLocal))
        && itypeGetDropFnDcl(glovar->vtype) == NULL
        && !itypeHoldsAtomic(glovar->vtype);
}

// Generate global variable
void genlGloVar(GenState *gen, VarDclNode *varnode) {
    LLVMValueRef global = genlGloVarGlobal(varnode);

    // A GPU's logical addressing keeps no pointer in memory, so on a GPU target
    // no global holds a borrow (a string literal's global is its text)
    if (gen->opt->gpu && !genlGloVarHasNul(varnode) && itypeCarriesBorrow(varnode->vtype))
        errorMsgNode((INode*)varnode, ErrorGpuRefGlobal,
            "On a GPU target a global may not hold a reference: a pointer cannot be kept in GPU memory. Keep an index into what it would point at instead.");

    // An extern global is defined in some other object file; this one only
    // names it, and a declaration may not lead a COMDAT
    if (!(varnode->dclinfo.facts & DclExternal))
        genlComdat(gen, global);

    if (!varnode->value) {
        // If no value on non-extern, initialize with the zero initializer. A
        // GPU's workgroup memory has none: each workgroup's copy starts
        // undefined, an OpVariable with no initializer (one would need
        // Vulkan's shaderZeroInitializeWorkgroupMemory)
        if (!(varnode->dclinfo.facts & DclExternal))
            LLVMSetInitializer(global, gen->opt->gpu && (varnode->dclinfo.facts & DclWorkgroup)
                ? LLVMGetUndef(genlType(gen, varnode->vtype)) : LLVMConstNull(genlType(gen,varnode->vtype)));
        return;
    }

    // The text, and the NUL after it that the variable's type does not count
    else if (genlGloVarHasNul(varnode)) {
        SLitNode *strnode = (SLitNode*)varnode->value;
        LLVMSetInitializer(global, LLVMConstStringInContext2(gen->context, strnode->strlit, strnode->strlen, 0));
    }
    else
        LLVMSetInitializer(global, genlExpr(gen, varnode->value));

    // Mark initialized, immutable global variable as constant,
    // so it goes into a faster memory page that we know we will never be mutated
    if (genlGloVarIsConstant(varnode))
        LLVMSetGlobalConstant(global, 1);
}

// Whether this object file defines a declared symbol rather than merely
// declaring it: the declaration is not externally supplied, its module is one
// this compile generates bodies for, and a function has a body to generate.
// An imported module's functions have bodies in the IR and are declarations
// here, which is why the module's flag decides and not the node alone.
//
// A generic's instance is the exception: every object that uses one defines it,
// whether its generic's module is generated here or not. The generic's package
// cannot know which instances its importers make, so it has none for them to
// link against (genlImportedInstances generates the bodies).
static int genlIsDefinedHere(INode *dclnode) {
    DclInfo *dclinfo = inodeGetDclInfo(dclnode);
    if (dclinfo->facts & DclExternal)
        return 0;
    if (dclIsInstance(dclnode))
        return dclnode->tag != FnDclTag || ((FnDclNode*)dclnode)->value != NULL;
    // A closure written in a body an importer expands is made again by every
    // object that expands it, and defined in each (internally: its name is the
    // object's own)
    ClosureInfo *closure = closureOfDcl(dclnode);
    if (closure && closure->expanded)
        return dclnode->tag != FnDclTag || ((FnDclNode*)dclnode)->value != NULL;
    ModuleNode *mod = dclInfoGetModule(dclnode);
    if (mod == NULL || !(mod->flags & FlagGenMod))
        return 0;
    return dclnode->tag != FnDclTag || ((FnDclNode*)dclnode)->value != NULL;
}

// What this object file does with a declared node's symbol.
//
// A generic's instance is defined in every object that uses it. In a described
// build that is several objects -- the generic's own package, and each package
// importing it -- so each copy is shared, and the linker keeps one. A compile
// with no build description is the program's only object, and its instances
// are its own, as its other definitions are.
static GenlDefinition genlDefinition(GenState *gen, INode *dclnode) {
    if (!genlIsDefinedHere(dclnode))
        return GenlDeclared;
    if (dclIsInstance(dclnode))
        return gen->opt->described ? GenlShared : GenlDefined;
    // The rule the include file's generator asks too, so the two agree (ir/export.c)
    return dclIsExported(gen->libroot, dclnode) ? GenlExported : GenlDefined;
}

// What this object does with a vtable it builds. Every object that coerces a
// type to a trait builds that pair's vtable, and a virtual reference carries its
// address to wherever it is passed: pattern matching tells the concrete type by
// comparing that address with its own object's vtable (genlIsType). So in a
// described build every copy is shared and the linker keeps one, as for an
// instance; alone, the program's vtables are its own.
GenlDefinition genlVtableDefinition(GenState *gen) {
    return gen->opt->described ? GenlShared : GenlDefined;
}

// Set a just-created global's linkage, storage class and calling convention
// together, from the declaring node's facts. The one place that decides them,
// so the COMDAT kind genlComdat later reads off the linkage cannot disagree
// with what was chosen here.
//
// The program rule: a definition is internal, since nothing outside this
// object may resolve against a program's symbols -- except 'main', which the C
// runtime resolves, and a public C-named one, which 'pub' and '@c' together
// export to C. A declaration is external, as an LLVM declaration can be nothing
// else. A system-convention ('@c(system)') function takes that convention
// whether it is defined here or not, and an 'extern' one is also imported from
// a DLL: the storage class is about reaching a symbol defined elsewhere, which
// a definition is not. Visibility is never set: a private name is a fact about
// the namespace, not the object file.
//
// The library rule adds one case: a definition the library exports to its
// importers (dclIsExported) keeps the external linkage LLVM gave it, and so
// also survives optimisation when nothing in the library itself uses it.
//
// A described build adds the shared case: a generic's instance, or a vtable,
// that every object using it defines is 'linkonce_odr', and genlComdat reads
// that as a COMDAT of kind 'any', so the linker keeps one of the identical
// copies and drops the rest. With 'nodeduplicate' the copies would be a
// duplicate-symbol error (LNK2005); internal, each object would keep its own,
// and two objects' vtables for one type would have two addresses.
//
// 'dclnode' is NULL for a vtable, which no node declares. 'defined' says what
// this object does with the symbol.
void genlLinkage(LLVMValueRef global, INode *dclnode, GenlDefinition defined) {
    if (defined == GenlShared) {
        LLVMSetLinkage(global, LLVMLinkOnceODRLinkage);
        return;
    }
    if (dclnode) {
        DclInfo *dclinfo = inodeGetDclInfo(dclnode);
        if (dclnode->tag == FnDclTag && (dclinfo->facts & DclSystemCC)) {
            if (genlSystemIsStdcall(LLVMGetTarget(LLVMGetGlobalParent(global))))
                LLVMSetFunctionCallConv(global, LLVMX86StdcallCallConv);
            if (dclinfo->facts & DclExternal)
                LLVMSetDLLStorageClass(global, LLVMDLLImportStorageClass);
        }
        if ((dclinfo->facts & DclCName) && !(dclinfo->facts & DclPrivate))
            return;
    }
    if (defined != GenlDefined)
        return;
    size_t namelen;
    const char *name = LLVMGetValueName2(global, &namelen);
    if (namelen == 4 && memcmp(name, "main", 4) == 0)
        return;
    LLVMSetLinkage(global, LLVMInternalLinkage);
}

// ---- One symbol, one global [Jon 25 Sep] ----------------------------------
//
// LLVM keeps one global per name: a second function or global added under a
// name the module already holds is renamed ('abs.1'), which nothing defines,
// and the link fails. Two declarations may spell one symbol legitimately -- two
// modules that each declare C's 'abs' -- so each global a declaration adds is
// checked for that rename, and genlClaimSymbol decides who has the symbol.

// Whether a global is local to this object: an internal or private symbol is
// reached through its LLVM value alone, and nothing links against its name
static int genlIsLocal(LLVMValueRef global) {
    LLVMLinkage linkage = LLVMGetLinkage(global);
    return linkage == LLVMInternalLinkage || linkage == LLVMPrivateLinkage;
}

// The LLVM global a declaring node's symbol is, beneath the recast through
// which a global carrying a NUL is reached
static LLVMValueRef genlSymGlobal(INode *node) {
    return node->tag == FnDclTag ? ((FnDclNode*)node)->llvmvar : genlGloVarGlobal((VarDclNode*)node);
}

// The declaration that added a global, or NULL for one the compiler made
// itself: a vtable, a thunk, a string literal, C's 'free', an intrinsic
static INode *genlSymOwner(GenState *gen, LLVMValueRef global) {
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(gen->symnodes, cnt, nodesp)) {
        if (genlSymGlobal(*nodesp) == global)
            return *nodesp;
    }
    return NULL;
}

// Whether two declarations of one symbol declare the same thing, as the object
// file sees it: two functions of one LLVM function type and one calling
// convention, or two globals of one LLVM value type, one permission, and both
// thread-local or neither
static int genlSymAgree(GenState *gen, INode *a, INode *b) {
    if (a->tag != b->tag)
        return 0;
    if (a->tag == FnDclTag)
        return genlFnDclType(gen, (FnDclNode*)a) == genlFnDclType(gen, (FnDclNode*)b)
            && (inodeGetDclInfo(a)->facts & DclSystemCC) == (inodeGetDclInfo(b)->facts & DclSystemCC);
    VarDclNode *va = (VarDclNode*)a;
    VarDclNode *vb = (VarDclNode*)b;
    return genlType(gen, va->vtype) == genlType(gen, vb->vtype) && permIsSame(va->perm, vb->perm)
        && (va->dclinfo.facts & DclThreadLocal) == (vb->dclinfo.facts & DclThreadLocal);
}

static void genlSymSetVar(INode *node, LLVMValueRef var) {
    if (node->tag == FnDclTag)
        ((FnDclNode*)node)->llvmvar = var;
    else
        ((VarDclNode*)node)->llvmvar = var;
}

static void genlSymDelete(LLVMValueRef global) {
    if (LLVMIsAFunction(global))
        LLVMDeleteFunction(global);
    else
        LLVMDeleteGlobal(global);
}

// A declaration's global has just been added, linkage and all, and was to be
// named 'symbol'. Where LLVM had to rename it, another global already has that
// name, and one of them gives way:
// - two symbols neither of which is C-named are two of Cone's own spellings
//   meeting, which is a compiler defect;
// - a local global takes no particular name, so a local newcomer keeps the name
//   LLVM gave it, and a local holder of the name gives it up;
// - two declarations the linker sees must agree (genlSymAgree), or it is
//   ErrorCNameConflict. Then a declaration shares the global already there,
//   and a definition takes it over from the declarations before it, so the
//   definition owns the symbol whichever is reached first. Two definitions are
//   ErrorCNameDefTwice.
// An error leaves the renamed global in place, so generation can carry on;
// genpgm then emits nothing.
static void genlClaimSymbol(GenState *gen, INode *node, LLVMValueRef global, GenlDefinition defined, char *symbol) {
    size_t namelen;
    const char *name = LLVMGetValueName2(global, &namelen);
    size_t symlen = strlen(symbol);
    if (namelen == symlen && memcmp(name, symbol, symlen) == 0) {
        nodesAdd(&gen->symnodes, node);
        return;
    }

    LLVMValueRef existing = LLVMGetNamedFunction(gen->module, symbol);
    if (existing == NULL)
        existing = LLVMGetNamedGlobal(gen->module, symbol);
    INode *owner = existing ? genlSymOwner(gen, existing) : NULL;
    if (existing == NULL || (owner && !(inodeGetDclInfo(node)->facts & DclCName)
        && !(inodeGetDclInfo(owner)->facts & DclCName)))
        errorUnreachable(node, "two declarations spelled one symbol, and neither has a C name");

    if (genlIsLocal(global)) {
        nodesAdd(&gen->symnodes, node);
        return;
    }
    if (genlIsLocal(existing)) {
        LLVMSetValueName2(existing, "", 0);
        LLVMSetValueName2(global, symbol, symlen);
        LLVMSetValueName2(existing, symbol, symlen);  // LLVM appends a suffix
        if (LLVMGetComdat(existing))
            genlComdat(gen, existing);   // a COMDAT is named for its symbol
        nodesAdd(&gen->symnodes, node);
        return;
    }

    // An external symbol the compiler declared itself, which has no declaring
    // node: an LLVM intrinsic or a C runtime entry it calls by name ('llvm.trap'
    // and 'cone_panicIndex', genlPanic). A declaration meeting one shares it
    // where it can
    if (owner == NULL) {
        if (node->tag == FnDclTag && defined == GenlDeclared
            && LLVMIsAFunction(existing) && LLVMIsDeclaration(existing)) {
            LLVMTypeRef fnptr = LLVMTypeOf(global);
            genlSymSetVar(node, LLVMTypeOf(existing) == fnptr ? existing : LLVMConstBitCast(existing, fnptr));
            LLVMDeleteFunction(global);
            nodesAdd(&gen->symnodes, node);
        }
        else
            errorMsgNode(node, ErrorCNameConflict,
                "The C name %s is a symbol the compiler generates itself. Give this declaration another C name.",
                symbol);
        return;
    }

    if (!genlSymAgree(gen, owner, node)) {
        errorMsgNode(node, ErrorCNameConflict,
            "The C name %s is declared differently at %s:%u. Every declaration of one C name must agree: a function in its signature, a global in its type, its permission and whether it is '@threadlocal'.",
            symbol, owner->lexer->url, owner->linenbr);
        return;
    }
    int ownerdefines = genlDefinition(gen, owner) != GenlDeclared;
    if (ownerdefines && defined != GenlDeclared) {
        errorMsgNode(node, ErrorCNameDefTwice,
            "The C name %s is defined already, at %s:%u. One C name has one definition: declare it without a body everywhere else.",
            symbol, owner->lexer->url, owner->linenbr);
        return;
    }
    if (defined == GenlDeclared) {
        genlSymSetVar(node, node->tag == FnDclTag ? ((FnDclNode*)owner)->llvmvar : ((VarDclNode*)owner)->llvmvar);
        genlSymDelete(global);
    }
    else {
        // No body refers to the declaration yet, but a vtable built while
        // typing a signature may
        LLVMValueRef var = node->tag == FnDclTag ? ((FnDclNode*)node)->llvmvar : ((VarDclNode*)node)->llvmvar;
        LLVMReplaceAllUsesWith(existing, var);
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(gen->symnodes, cnt, nodesp)) {
            if (genlSymGlobal(*nodesp) == existing)
                genlSymSetVar(*nodesp, var);
        }
        genlSymDelete(existing);
        LLVMSetValueName2(global, symbol, symlen);
    }
    nodesAdd(&gen->symnodes, node);
}

// Generate LLVMValueRef for a global variable
// It sets appropriate visibility, linkage and constant flags for the linker
void genlGloVarName(GenState *gen, VarDclNode *glovar) {
    // Named once: an instance's static may be reached both by the symbol pass
    // and by genlImportedInstances
    if (glovar->llvmvar)
        return;
    char symbol[2048];
    LLVMTypeRef vartype = genlType(gen, glovar->vtype);
    LLVMValueRef global;
    // A string literal's text is stored with a NUL after it, for C, as the
    // literal's own global is. Every Cone use goes through a pointer to the
    // variable's type, so the NUL is not counted and no Cone store reaches it.
    if (genlGloVarHasNul(glovar)) {
        SLitNode *strnode = (SLitNode*)glovar->value;
        LLVMTypeRef nultype = LLVMArrayType(LLVMInt8TypeInContext(gen->context), strnode->strlen + 1);
        global = LLVMAddGlobal(gen->module, nultype, nameSymbol(symbol, (INode*)glovar));
        // On a GPU target the global is in an address space of its own, and
        // its uses take the flat address (genlFlatAddr)
        glovar->llvmvar = gen->opt->gpu ? global : LLVMConstBitCast(global, LLVMPointerType(vartype, 0));
    }
    // On a GPU target a '@workgroup' global is in the Workgroup storage class
    // (genlgpusync.c); everywhere else it is an ordinary global
    else if (gen->opt->gpu && (glovar->dclinfo.facts & DclWorkgroup))
        global = glovar->llvmvar = LLVMAddGlobalInAddressSpace(gen->module, vartype,
            nameSymbol(symbol, (INode*)glovar), genlGpuGlobalSpace(glovar));
    else
        global = glovar->llvmvar = LLVMAddGlobal(gen->module, vartype, nameSymbol(symbol, (INode*)glovar));

    // A thread-local's storage is each thread's own copy, its declarations
    // elsewhere marked alike so every object reaches it the same way. The model
    // is general-dynamic, LLVM's default, which is right whether the global ends
    // up in the program or in a shared library: a linker building an executable
    // relaxes it to the cheaper models itself, and Windows has one TLS access
    // sequence (through the TEB and '_tls_index') whatever the model says.
    if (glovar->dclinfo.facts & DclThreadLocal)
        LLVMSetThreadLocal(global, 1);

    // Mark immutable global variables as 'constant', so they can appear in immutable blocks
    // This improves performance
    if (genlGloVarIsConstant(glovar))
        LLVMSetGlobalConstant(global, 1);

    GenlDefinition defined = genlDefinition(gen, (INode*)glovar);
    genlLinkage(global, (INode*)glovar, defined);
    genlClaimSymbol(gen, (INode*)glovar, global, defined, symbol);
}

// Do two paths name the same file, a '\' being a '/'? The command line spells the
// main file as the user typed it, and a lexer's url as a folder walk joined it.
static int genlSamePath(const char *a, const char *b) {
    for (; *a && *b; ++a, ++b) {
        char ca = *a == '\\' ? '/' : *a;
        char cb = *b == '\\' ? '/' : *b;
        if (ca != cb)
            return 0;
    }
    return *a == *b;
}

// The debug info file of the source a node was written in. A file is named as a
// diagnostic names it (its lexer's url, which a line mark may have renamed to the
// source an include file was made from), and one DIFile is made for each name.
LLVMMetadataRef genlDiFile(GenState *gen, INode *node) {
    if (node == NULL || node->lexer == NULL || node->lexer->url == NULL
        || genlSamePath(node->lexer->url, gen->opt->srcpath))
        return gen->difile;
    const char *url = node->lexer->url;
    for (GenDiFile *known = gen->difiles; known; known = known->next) {
        if (genlSamePath(known->url, url))
            return known->file;
    }
    GenDiFile *made = memAllocBlk(sizeof(GenDiFile));
    made->url = url;
    made->file = LLVMDIBuilderCreateFile(gen->dibuilder, url, strlen(url), ".", 1);
    made->next = gen->difiles;
    gen->difiles = made;
    return made->file;
}

// ---- Debug info for variables ------------------------------------------------
//
// A debug build (not release, not a GPU's) says what its parameters and locals are, so a
// debugger can show them: a DILocalVariable for each, bound to the stack slot that
// holds it by a declare record. Only a type debug info can describe exactly is
// described: the numbers, 'bool', 'char', structs, enums and their arms, references,
// slices, virtual references, tuples, vectors and fixed arrays (generation.md,
// "Variables"). A variable of any other type (a future, an actor, a vector of 'bool'
// lanes) gets no description rather than a wrong one.

// A struct debug info describes: a plain one, laid out as its fields in order and
// nothing else (no tag, base trait, generator frame or padding). A generic instance
// ('List[i64]') and a closure's hidden struct are plain structs of their own fields.
static int genlDiPlainStruct(GenState *gen, StructNode *strnode) {
    if (strnode->tag != StructTag || (strnode->flags & (TraitType | HasTagField | DeclaredOpaque))
        || strnode->derived || strnode->namesym == NULL)
        return 0;
    // A struct that is an enum's arm is laid out with the enum's fields first; one that
    // only names a trait it fills ('is Default') is its own fields
    StructNode *base = structGetBaseTrait(strnode);
    if (base && (base->flags & HasTagField))
        return 0;
    LLVMTypeRef lltype = genlType(gen, (INode *)strnode);
    return LLVMGetTypeKind(lltype) == LLVMStructTypeKind && !LLVMIsOpaqueStruct(lltype)
        && LLVMCountStructElementTypes(lltype) == strnode->fields.used;
}

static LLVMMetadataRef genlDiType(GenState *gen, INode *type, int depth);
static LLVMMetadataRef genlDiRef(GenState *gen, INode *dcl, const char *name, int depth);

// How deep genlDiType follows a type's parts. A type reached again through itself names
// the description being made (genlDiRemember), so only a very deep chain reaches this.
#define GenDiDepthMax 32

// The description of a struct or enum made so far, or its forward declaration while its
// members are made. *found says whether the type has been seen.
static LLVMMetadataRef genlDiRecall(GenState *gen, INode *type, int *found) {
    for (GenDiType *known = gen->ditypes[((uintptr_t)type >> 4) % GenDiTypeBuckets]; known; known = known->next) {
        if (known->type == type) {
            *found = 1;
            return known->ditype;
        }
    }
    *found = 0;
    return NULL;
}

// Note the description (or the forward declaration) of a struct or enum
static void genlDiRemember(GenState *gen, INode *type, LLVMMetadataRef ditype) {
    GenDiType **bucket = &gen->ditypes[((uintptr_t)type >> 4) % GenDiTypeBuckets];
    for (GenDiType *known = *bucket; known; known = known->next) {
        if (known->type == type) {
            known->ditype = ditype;
            return;
        }
    }
    GenDiType *made = memAllocBlk(sizeof(GenDiType));
    made->type = type;
    made->ditype = ditype;
    made->next = *bucket;
    *bucket = made;
}

// A struct or enum as a forward declaration, which stands for it where its own parts
// reach it again ('struct Node {next: Option[&Node]}'): the finished type replaces it
static LLVMMetadataRef genlDiForward(GenState *gen, INode *type, const char *name, LLVMMetadataRef difile,
        unsigned line, LLVMTypeRef lltype) {
    enum { DwTagStructureType = 0x13 };
    LLVMMetadataRef fwd = LLVMDIBuilderCreateReplaceableCompositeType(gen->dibuilder, DwTagStructureType,
        name, strlen(name), NULL, difile, line, 0, LLVMABISizeOfType(gen->datalayout, lltype) * 8,
        LLVMABIAlignmentOfType(gen->datalayout, lltype) * 8, LLVMDIFlagZero, "", 0);
    genlDiRemember(gen, type, fwd);
    return fwd;
}

// The finished type takes the forward declaration's place wherever it was used
static LLVMMetadataRef genlDiFinish(GenState *gen, INode *type, LLVMMetadataRef fwd, LLVMMetadataRef done) {
    LLVMMetadataReplaceAllUsesWith(fwd, done);
    genlDiRemember(gen, type, done);
    return done;
}

// A type's name as a diagnostic spells it: a reference as written ('&mut Point'), an
// instance with its type arguments ('Dict[str, i64]'), anything else by its name
static const char *genlDiSpell(char *buf, size_t size, INode *type) {
    INode *dcl = itypeGetTypeDcl(type);
    buf[0] = '\0';
    if (dcl->tag == StructTag && (strchr(&((StructNode *)dcl)->namesym->namestr, '[')
        || itypeInstanceTypeArgs(dcl)))
        return propagateSpell(buf, size, dcl);
    // A tuple as it is written, '(i64, f64)' (a diagnostic says only 'a tuple')
    if (dcl->tag == TTupleTag) {
        size_t used = snprintf(buf, size, "(");
        INode **elemp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)dcl)->elems, cnt, elemp)) {
            char inner[256];
            genlDiSpell(inner, sizeof(inner), *elemp);
            if (used < size)
                used += snprintf(buf + used, size - used, "%s%s", used > 1 ? ", " : "", inner);
        }
        if (used < size)
            snprintf(buf + used, size - used, ")");
        return buf;
    }
    itypeSpellCat(buf, size, dcl, 0);
    // A reference to an instance: the spelling names the instance without its type
    // arguments ('&mut List'), so they are put back ('&mut List[i64]'). One to a
    // tuple is spelled 'a tuple' there, and gets the tuple's spelling.
    INode *pointee = dcl->tag == PtrTag ? ((StarNode *)dcl)->vtexp
        : dcl->tag == RefTag || dcl->tag == ArrayRefTag ? ((RefNode *)dcl)->vtexp : NULL;
    INode *pdcl = pointee && isTypeNode(pointee) ? itypeGetTypeDcl(pointee) : NULL;
    int instance = pdcl && pdcl->tag == StructTag && itypeInstanceTypeArgs(pdcl);
    if (instance || (pdcl && pdcl->tag == TTupleTag)) {
        size_t used = strlen(buf);
        const char *spelling = itypeName(pdcl);
        size_t namelen = strlen(spelling);
        if (used >= namelen && strcmp(buf + used - namelen, spelling) == 0) {
            buf[used - namelen] = '\0';
            char inner[256];
            if (instance)
                propagateSpell(inner, sizeof(inner), pdcl);
            else
                genlDiSpell(inner, sizeof(inner), pdcl);
            snprintf(buf + used - namelen, size - (used - namelen), "%s", inner);
        }
    }
    return buf;
}

// The integer type a tag is stored as, as debug info names it
static LLVMMetadataRef genlDiTagType(GenState *gen, EnumNode *tag) {
    enum { DwAteSigned = 0x05, DwAteUnsigned = 0x07 };
    char name[8];
    unsigned bits = tag->bytes * 8;
    snprintf(name, sizeof(name), "%c%u", tag->issigned ? 'i' : 'u', bits);
    return LLVMDIBuilderCreateBasicType(gen->dibuilder, name, strlen(name), bits,
        tag->issigned ? DwAteSigned : DwAteUnsigned, LLVMDIFlagZero);
}

// An enum's tag as an enumeration type over its integer, each arm's name and number, named for
// the enum (with '.tag' where an arm holds something, since the enum is then a struct of that
// name). *payload says whether any arm holds something. NULL if an arm is not one it describes.
// Made once for an enum, whichever of its arms asks (kept under its 'derived' list).
static LLVMMetadataRef genlDiTagEnum(GenState *gen, StructNode *base, EnumNode *tagnode, const char *name,
        LLVMMetadataRef difile, int *payload) {
    unsigned narms = 0;
    LLVMMetadataRef *enumerators = memAllocBlk(base->derived->used * sizeof(LLVMMetadataRef));
    unsigned ownfields = base->fields.used;
    INode **nodesp;
    uint32_t cnt;
    *payload = 0;
    for (nodesFor(base->derived, cnt, nodesp)) {
        StructNode *arm = (StructNode *)*nodesp;
        if (arm->tag != StructTag || arm->namesym == NULL || arm->fields.used < ownfields)
            return NULL;
        const char *armname = &arm->namesym->namestr;
        enumerators[narms++] = LLVMDIBuilderCreateEnumerator(gen->dibuilder, armname, strlen(armname),
            arm->tagnbr, !tagnode->issigned);
        if (arm->fields.used > ownfields)
            *payload = 1;
    }
    int found;
    LLVMMetadataRef known = genlDiRecall(gen, (INode *)base->derived, &found);
    if (found)
        return known;
    char tagname[560];
    snprintf(tagname, sizeof(tagname), *payload ? "%s.tag" : "%s", name);
    LLVMMetadataRef tagtype = LLVMDIBuilderCreateEnumerationType(gen->dibuilder, NULL, tagname, strlen(tagname),
        difile, base->linenbr, tagnode->bytes * 8, tagnode->bytes * 8, enumerators, narms,
        genlDiTagType(gen, tagnode));
    genlDiRemember(gen, (INode *)base->derived, tagtype);
    return tagtype;
}

// An enum (a tagged trait and its variants) as debug info describes it, or NULL when it
// is not one it describes. Its name is the Cone spelling: a plain enum's, or an 'Option'
// instance's as a diagnostic prints it ('Option[i64]'); any other generic instance is not
// described. The tag is an enumeration type over its integer, with each arm's name and
// number. An enum whose arms hold nothing is that enumeration alone. Any other enum is a
// struct of its size holding the tag at the offset the code generator gave it, then a
// union of a struct per arm that holds something, each named for its arm, whose members
// sit at the offsets of the arm's own LLVM type. A nullable-pointer enum (an 'Option' of a
// reference, stored as the pointer with null for the empty arm) is described as what is
// stored: a pointer, which points at no described type.
static LLVMMetadataRef genlDiEnum(GenState *gen, StructNode *base, int depth) {
    if (base->basetrait || base->derived == NULL || base->derived->used == 0
        || (base->flags & (HasTagField | SameSize)) != (HasTagField | SameSize)
        || base->namesym == NULL || base->genericinfo || base->siblings)
        return NULL;
    char spelled[512];
    const char *name = &base->namesym->namestr;
    name = genlDiSpell(spelled, sizeof(spelled), (INode *)base);
    LLVMTypeRef lltype = genlType(gen, (INode *)base);
    LLVMMetadataRef difile = genlDiFile(gen, (INode *)base);
    if (base->flags & NullablePtr) {
        // An Option of a fat reference (a virtual reference, a slice) is stored as the pair the
        // reference is, a null first word meaning None: described as that pair under this name
        if (LLVMGetTypeKind(lltype) == LLVMStructTypeKind) {
            INode **armp;
            uint32_t armcnt;
            for (nodesFor(base->derived, armcnt, armp)) {
                StructNode *arm = (StructNode *)*armp;
                if (arm->tag != StructTag || arm->fields.used != base->fields.used + 1)
                    continue;
                INode *held = itypeGetTypeDcl(((FieldDclNode *)nodelistGet(&arm->fields, base->fields.used))->vtype);
                if ((held->tag == RefTag || held->tag == ArrayRefTag || held->tag == VirtRefTag)
                    && depth < GenDiDepthMax)
                    return genlDiRef(gen, held, name, depth + 1);
            }
            return NULL;
        }
        if (LLVMGetTypeKind(lltype) != LLVMPointerTypeKind)
            return NULL;
        // The pointer stored, to what the arm that holds it points at
        LLVMMetadataRef pointee = NULL;
        INode **armp;
        uint32_t armcnt;
        for (nodesFor(base->derived, armcnt, armp)) {
            StructNode *arm = (StructNode *)*armp;
            if (arm->tag != StructTag || arm->fields.used != base->fields.used + 1)
                continue;
            INode *held = itypeGetTypeDcl(((FieldDclNode *)nodelistGet(&arm->fields, base->fields.used))->vtype);
            if ((held->tag == RefTag || held->tag == PtrTag) && depth < GenDiDepthMax)
                pointee = genlDiType(gen, held->tag == PtrTag ? ((StarNode *)held)->vtexp
                    : ((RefNode *)held)->vtexp, depth + 1);
        }
        return LLVMDIBuilderCreatePointerType(gen->dibuilder, pointee,
            LLVMABISizeOfType(gen->datalayout, lltype) * 8,
            LLVMABIAlignmentOfType(gen->datalayout, lltype) * 8, 0, name, strlen(name));
    }
    if (LLVMGetTypeKind(lltype) != LLVMStructTypeKind || LLVMIsOpaqueStruct(lltype))
        return NULL;

    // The tag: the field of the enumeration type, wherever the enum put it
    unsigned tagidx = 0;
    FieldDclNode *tagfld = NULL;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&base->fields, cnt, nodesp), ++tagidx) {
        if (itypeGetTypeDcl(((FieldDclNode *)*nodesp)->vtype)->tag == EnumTag) {
            tagfld = (FieldDclNode *)*nodesp;
            break;
        }
    }
    if (tagfld == NULL || tagidx >= LLVMCountStructElementTypes(lltype))
        return NULL;
    EnumNode *tagnode = (EnumNode *)itypeGetTypeDcl(tagfld->vtype);
    int payload = 0;
    unsigned ownfields = base->fields.used;
    LLVMMetadataRef tagtype = genlDiTagEnum(gen, base, tagnode, name, difile, &payload);
    if (tagtype == NULL)
        return NULL;
    unsigned long long size = LLVMABISizeOfType(gen->datalayout, lltype);
    unsigned long long tagoff = LLVMOffsetOfElement(gen->datalayout, lltype, tagidx);
    if (!payload && ownfields == 1 && tagoff == 0 && size == tagnode->bytes)
        return tagtype;

    unsigned nmembers = 0;
    LLVMMetadataRef members[2];
    members[nmembers++] = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL, "tag", 3, difile,
        base->linenbr, tagnode->bytes * 8, tagnode->bytes * 8, tagoff * 8, LLVMDIFlagZero, tagtype);
    LLVMMetadataRef fwd = NULL;
    if (payload) {
        // Each arm holding something: a struct of the fields it adds, offsets from the union's start,
        // which is the first byte any of them uses
        unsigned long long start = size;
        for (nodesFor(base->derived, cnt, nodesp)) {
            StructNode *arm = (StructNode *)*nodesp;
            LLVMTypeRef armtype = arm->llvmtype;
            if (arm->fields.used == ownfields)
                continue;
            if (armtype == NULL || LLVMGetTypeKind(armtype) != LLVMStructTypeKind
                || LLVMCountStructElementTypes(armtype) < arm->fields.used)
                return NULL;
            for (unsigned idx = ownfields; idx < arm->fields.used; ++idx) {
                unsigned long long off = LLVMOffsetOfElement(gen->datalayout, armtype, idx);
                if (off < start)
                    start = off;
            }
        }
        fwd = genlDiForward(gen, (INode *)base, name, difile, base->linenbr, lltype);
        unsigned long long unionsize = size - start;
        unsigned nstructs = 0;
        LLVMMetadataRef *structs = memAllocBlk(base->derived->used * sizeof(LLVMMetadataRef));
        for (nodesFor(base->derived, cnt, nodesp)) {
            StructNode *arm = (StructNode *)*nodesp;
            LLVMTypeRef armtype = arm->llvmtype;
            if (arm->fields.used == ownfields)
                continue;
            LLVMMetadataRef *armmembers = memAllocBlk((arm->fields.used - ownfields) * sizeof(LLVMMetadataRef));
            unsigned nmem = 0;
            for (unsigned idx = ownfields; idx < arm->fields.used; ++idx) {
                FieldDclNode *fld = (FieldDclNode *)nodelistGet(&arm->fields, idx);
                LLVMMetadataRef fldtype = fld->tag == FieldDclTag && !fld->hop && fld->namesym && depth < GenDiDepthMax
                    ? genlDiType(gen, fld->vtype, depth + 1) : NULL;
                if (fldtype == NULL)
                    continue;
                LLVMTypeRef fldllvm = LLVMStructGetTypeAtIndex(armtype, idx);
                armmembers[nmem++] = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL,
                    &fld->namesym->namestr, strlen(&fld->namesym->namestr), difile, fld->linenbr,
                    LLVMABISizeOfType(gen->datalayout, fldllvm) * 8,
                    LLVMABIAlignmentOfType(gen->datalayout, fldllvm) * 8,
                    (LLVMOffsetOfElement(gen->datalayout, armtype, idx) - start) * 8, LLVMDIFlagZero, fldtype);
            }
            const char *armname = &arm->namesym->namestr;
            unsigned armalign =LLVMABIAlignmentOfType(gen->datalayout, armtype) * 8;
            LLVMMetadataRef armstruct = LLVMDIBuilderCreateStructType(gen->dibuilder, NULL, armname,
                strlen(armname), difile, arm->linenbr, unionsize * 8, armalign, LLVMDIFlagZero, NULL,
                armmembers, nmem, 0, NULL, "", 0);
            structs[nstructs++] = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL, armname, strlen(armname),
                difile, arm->linenbr, unionsize * 8, armalign, 0, LLVMDIFlagZero, armstruct);
        }
        unsigned align = LLVMABIAlignmentOfType(gen->datalayout, lltype) * 8;
        LLVMMetadataRef uni = LLVMDIBuilderCreateUnionType(gen->dibuilder, NULL, "payload", 7, difile,
            base->linenbr, unionsize * 8, align, LLVMDIFlagZero, structs, nstructs, 0, "", 0);
        members[nmembers++] = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL, "payload", 7, difile,
            base->linenbr, unionsize * 8, align, start * 8, LLVMDIFlagZero, uni);
    }
    LLVMMetadataRef done = LLVMDIBuilderCreateStructType(gen->dibuilder, NULL, name, strlen(name), difile,
        base->linenbr, size * 8, LLVMABIAlignmentOfType(gen->datalayout, lltype) * 8, LLVMDIFlagZero, NULL,
        members, nmembers, 0, NULL, "", 0);
    return fwd ? genlDiFinish(gen, (INode *)base, fwd, done) : done;
}

// The vtable a virtual reference points at, as a struct named for its trait ('Shape vtable'): a
// member for each slot of the code generator's layout (genlVtableType), at the slot's offset. A
// method is a function pointer named for it, a field the 32-bit offset of that field in the object
// ('<field>.offset'), and the last slot, 'typerecord', the implementer's type record, which only an
// owner reads. Made once for a vtable.
static LLVMMetadataRef genlDiVtable(GenState *gen, Vtable *vtable, const char *traitname, LLVMMetadataRef difile) {
    int found;
    LLVMMetadataRef known = genlDiRecall(gen, (INode *)vtable, &found);
    if (found)
        return known;
    LLVMTypeRef lltype = vtable->llvmvtable;
    LLVMMetadataRef ditype = NULL;
    if (lltype && LLVMGetTypeKind(lltype) == LLVMStructTypeKind && !LLVMIsOpaqueStruct(lltype)
        && LLVMCountStructElementTypes(lltype) == vtable->methfld->used + 1) {
        unsigned ptrbits = LLVMPointerSize(gen->datalayout) * 8;
        LLVMMetadataRef *members = memAllocBlk((vtable->methfld->used + 1) * sizeof(LLVMMetadataRef));
        LLVMMetadataRef offsettype = NULL;
        unsigned index = 0;
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(vtable->methfld, cnt, nodesp), ++index) {
            INode *slot = *nodesp;
            Name *slotname = slot->tag == FnDclTag ? ((FnDclNode *)slot)->namesym : ((FieldDclNode *)slot)->namesym;
            char membername[300];
            snprintf(membername, sizeof(membername), slot->tag == FnDclTag ? "%s" : "%s.offset",
                slotname ? &slotname->namestr : "?");
            LLVMMetadataRef slottype;
            if (slot->tag == FnDclTag)
                slottype = LLVMDIBuilderCreatePointerType(gen->dibuilder,
                    LLVMDIBuilderCreateSubroutineType(gen->dibuilder, difile, NULL, 0, LLVMDIFlagZero),
                    ptrbits, ptrbits, 0, membername, strlen(membername));
            else {
                if (offsettype == NULL)
                    offsettype = LLVMDIBuilderCreateBasicType(gen->dibuilder, "u32", 3, 32, 0x07, LLVMDIFlagZero);
                slottype = offsettype;
            }
            LLVMTypeRef slotllvm = LLVMStructGetTypeAtIndex(lltype, index);
            members[index] = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL, membername, strlen(membername),
                difile, 0, LLVMABISizeOfType(gen->datalayout, slotllvm) * 8,
                LLVMABIAlignmentOfType(gen->datalayout, slotllvm) * 8,
                LLVMOffsetOfElement(gen->datalayout, lltype, index) * 8, LLVMDIFlagZero, slottype);
        }
        members[index] = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL, "typerecord", 10, difile, 0,
            ptrbits, ptrbits, LLVMOffsetOfElement(gen->datalayout, lltype, index) * 8, LLVMDIFlagZero,
            LLVMDIBuilderCreatePointerType(gen->dibuilder, NULL, ptrbits, ptrbits, 0, "", 0));
        char name[600];
        snprintf(name, sizeof(name), "%s vtable", traitname);
        ditype = LLVMDIBuilderCreateStructType(gen->dibuilder, NULL, name, strlen(name), difile, 0,
            LLVMABISizeOfType(gen->datalayout, lltype) * 8, LLVMABIAlignmentOfType(gen->datalayout, lltype) * 8,
            LLVMDIFlagZero, NULL, members, index + 1, 0, NULL, "", 0);
    }
    genlDiRemember(gen, (INode *)vtable, ditype);
    return ditype;
}

// A reference, a raw pointer or a slice ('dcl' one of them), named 'name':
// - A reference of any permission or region, or a raw pointer, is a pointer to its pointee's type
//   (void where that is not described): it addresses the value, past any region header (an 'Rc'
//   count) which is not described.
// - A slice, and a reference that carries its body's length, is the struct of its two stored
//   fields, 'ptr' and 'len'.
// - A virtual reference is the fat pair it is stored as: 'object', a pointer to nothing (the
//   concrete type is not known statically), and 'vtable', a pointer to the trait's vtable
//   (genlDiVtable).
static LLVMMetadataRef genlDiRef(GenState *gen, INode *dcl, const char *name, int depth) {
    LLVMTypeRef lltype = genlType(gen, dcl);
    unsigned ptrbits = LLVMPointerSize(gen->datalayout) * 8;
    if (dcl->tag == VirtRefTag) {
        INode *trait = itypeGetTypeDcl(((RefNode *)dcl)->vtexp);
        if (trait->tag != StructTag || ((StructNode *)trait)->vtable == NULL
            || LLVMGetTypeKind(lltype) != LLVMStructTypeKind || LLVMCountStructElementTypes(lltype) != 2)
            return NULL;
        char spelled[512];
        genlDiSpell(spelled, sizeof(spelled), trait);
        LLVMMetadataRef difile = genlDiFile(gen, trait);
        LLVMMetadataRef divtable = genlDiVtable(gen, ((StructNode *)trait)->vtable, spelled, difile);
        LLVMMetadataRef members[2];
        members[0] = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL, "object", 6, difile, 0, ptrbits, ptrbits,
            LLVMOffsetOfElement(gen->datalayout, lltype, 0) * 8, LLVMDIFlagZero,
            LLVMDIBuilderCreatePointerType(gen->dibuilder, NULL, ptrbits, ptrbits, 0, "", 0));
        members[1] = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL, "vtable", 6, difile, 0, ptrbits, ptrbits,
            LLVMOffsetOfElement(gen->datalayout, lltype, 1) * 8, LLVMDIFlagZero,
            LLVMDIBuilderCreatePointerType(gen->dibuilder, divtable, ptrbits, ptrbits, 0, "", 0));
        return LLVMDIBuilderCreateStructType(gen->dibuilder, NULL, name, strlen(name), difile, 0,
            LLVMABISizeOfType(gen->datalayout, lltype) * 8, LLVMABIAlignmentOfType(gen->datalayout, lltype) * 8,
            LLVMDIFlagZero, NULL, members, 2, 0, NULL, "", 0);
    }
    INode *pointee = dcl->tag == PtrTag ? ((StarNode *)dcl)->vtexp : ((RefNode *)dcl)->vtexp;
    // A slice's element is what it points at; a reference that carries its body's length
    // ('&str', '&Array[T]' held as a reference) points at the body's elements
    INode *elem = dcl->tag == RefTag && refIsFat((RefNode *)dcl) ? itypeLenBodyElem(pointee) : pointee;
    LLVMMetadataRef dipointee = depth < GenDiDepthMax ? genlDiType(gen, elem, depth + 1) : NULL;
    if (LLVMGetTypeKind(lltype) == LLVMPointerTypeKind)
        return LLVMDIBuilderCreatePointerType(gen->dibuilder, dipointee, ptrbits, ptrbits, 0,
            name, strlen(name));
    if (LLVMGetTypeKind(lltype) != LLVMStructTypeKind || LLVMCountStructElementTypes(lltype) != 2)
        return NULL;
    LLVMMetadataRef difile = genlDiFile(gen, dcl);
    LLVMMetadataRef members[2];
    members[0] = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL, "ptr", 3, difile, 0, ptrbits, ptrbits,
        LLVMOffsetOfElement(gen->datalayout, lltype, 0) * 8, LLVMDIFlagZero,
        LLVMDIBuilderCreatePointerType(gen->dibuilder, dipointee, ptrbits, ptrbits, 0, "", 0));
    LLVMTypeRef lentype = LLVMStructGetTypeAtIndex(lltype, 1);
    LLVMMetadataRef usizeti = genlDiType(gen, (INode *)usizeType, depth + 1);
    members[1] = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL, "len", 3, difile, 0,
        LLVMABISizeOfType(gen->datalayout, lentype) * 8, LLVMABIAlignmentOfType(gen->datalayout, lentype) * 8,
        LLVMOffsetOfElement(gen->datalayout, lltype, 1) * 8, LLVMDIFlagZero, usizeti);
    return LLVMDIBuilderCreateStructType(gen->dibuilder, NULL, name, strlen(name), difile, 0,
        LLVMABISizeOfType(gen->datalayout, lltype) * 8, LLVMABIAlignmentOfType(gen->datalayout, lltype) * 8,
        LLVMDIFlagZero, NULL, members, 2, 0, NULL, "", 0);
}

// The enum an enum arm belongs to, or NULL when 'arm' is not an arm of an enum debug info describes
// (the same enums genlDiEnum describes)
static StructNode *genlDiArmEnum(StructNode *arm) {
    if (arm->tag != StructTag || arm->namesym == NULL || arm->basetrait == NULL || (arm->flags & TraitType))
        return NULL;
    StructNode *base = structGetBaseTrait(arm);
    if (base == NULL || base == arm || base->basetrait || base->derived == NULL || base->derived->used == 0
        || (base->flags & (HasTagField | SameSize)) != (HasTagField | SameSize)
        || base->namesym == NULL || base->genericinfo || base->siblings)
        return NULL;
    return base;
}

// An enum arm as a type of its own (the target of '&Circle'): a struct named for the arm, holding
// the enum's own fields (the tag, as the enum's enumeration) and the arm's fields, at the offsets of
// the arm's LLVM type, which is the enum's size. NULL where the arm is stored as a bare pointer
// (a nullable-pointer enum).
static LLVMMetadataRef genlDiArm(GenState *gen, StructNode *arm, StructNode *base, int depth) {
    LLVMTypeRef lltype = genlType(gen, (INode *)arm);
    if (LLVMGetTypeKind(lltype) != LLVMStructTypeKind || LLVMIsOpaqueStruct(lltype)
        || LLVMCountStructElementTypes(lltype) < arm->fields.used)
        return NULL;
    char spelled[512];
    const char *name = genlDiSpell(spelled, sizeof(spelled), (INode *)arm);
    char enumspelled[512];
    genlDiSpell(enumspelled, sizeof(enumspelled), (INode *)base);
    LLVMMetadataRef difile = genlDiFile(gen, (INode *)arm);
    LLVMMetadataRef fwd = genlDiForward(gen, (INode *)arm, name, difile, arm->linenbr, lltype);
    LLVMMetadataRef *members = memAllocBlk((arm->fields.used + 1) * sizeof(LLVMMetadataRef));
    unsigned nmembers = 0;
    unsigned index = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&arm->fields, cnt, nodesp), ++index) {
        FieldDclNode *fld = (FieldDclNode *)*nodesp;
        INode *fldtypedcl = itypeGetTypeDcl(fld->vtype);
        const char *fldname;
        LLVMMetadataRef fldtype = NULL;
        if (fldtypedcl->tag == EnumTag) {
            int payload;
            fldname = "tag";
            fldtype = genlDiTagEnum(gen, base, (EnumNode *)fldtypedcl, enumspelled, difile, &payload);
        }
        else if (fld->tag == FieldDclTag && !fld->hop && fld->namesym) {
            fldname = &fld->namesym->namestr;
            fldtype = depth < GenDiDepthMax ? genlDiType(gen, fld->vtype, depth + 1) : NULL;
        }
        if (fldtype == NULL)
            continue;   // a field not described is left out of the members, not described wrongly
        LLVMTypeRef fldllvm = arm->isunionc ? genlType(gen, fld->vtype) : LLVMStructGetTypeAtIndex(lltype, index);
        members[nmembers++] = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL, fldname, strlen(fldname),
            difile, fldtypedcl->tag == EnumTag ? base->linenbr : fld->linenbr,
            LLVMABISizeOfType(gen->datalayout, fldllvm) * 8, LLVMABIAlignmentOfType(gen->datalayout, fldllvm) * 8,
            arm->isunionc ? 0 : LLVMOffsetOfElement(gen->datalayout, lltype, index) * 8, LLVMDIFlagZero, fldtype);
    }
    return genlDiFinish(gen, (INode *)arm, fwd, LLVMDIBuilderCreateStructType(gen->dibuilder, NULL,
        name, strlen(name), difile, arm->linenbr, LLVMABISizeOfType(gen->datalayout, lltype) * 8,
        LLVMABIAlignmentOfType(gen->datalayout, lltype) * 8, LLVMDIFlagZero, NULL,
        members, nmembers, 0, NULL, "", 0));
}

// The debug info type of a Cone type, or NULL if debug info does not describe it
static LLVMMetadataRef genlDiType(GenState *gen, INode *type, int depth) {
    INode *dcl = itypeGetTypeDcl(type);
    switch (dcl->tag) {
    case IntNbrTag: case UintNbrTag: case FloatNbrTag:
    {
        NbrNode *nbr = (NbrNode *)dcl;
        uint64_t bits = nbr->bits;
        // DWARF's base type encodings (DW_ATE_*), which the debug info C API takes as a bare number
        enum { DwAteBoolean = 0x02, DwAteFloat = 0x04, DwAteSigned = 0x05, DwAteUnsigned = 0x07, DwAteUtf = 0x10 };
        LLVMDWARFTypeEncoding encoding;
        if (dcl == (INode *)boolType) {
            bits = 8;   // a bool's slot is a byte holding 0 or 1
            encoding = DwAteBoolean;
        }
        else if (dcl == (INode *)charType)
            encoding = DwAteUtf;
        else if (nbr->bits != 8 && nbr->bits != 16 && nbr->bits != 32 && nbr->bits != 64)
            return NULL;
        else
            encoding = dcl->tag == FloatNbrTag ? DwAteFloat
                : dcl->tag == IntNbrTag ? DwAteSigned : DwAteUnsigned;
        return LLVMDIBuilderCreateBasicType(gen->dibuilder, &nbr->namesym->namestr,
            strlen(&nbr->namesym->namestr), bits, encoding, LLVMDIFlagZero);
    }
    case StructTag:
    {
        StructNode *strnode = (StructNode *)dcl;
        int seen;
        LLVMMetadataRef known = genlDiRecall(gen, dcl, &seen);
        if (seen)
            return known;   // described, found not described, or being described (its forward declaration)
        if (depth >= GenDiDepthMax)
            return NULL;    // too deep to follow: not remembered, so a shallower use may still describe it
        LLVMMetadataRef ditype = NULL;
        if ((strnode->flags & HasTagField) && strnode->basetrait == NULL)
            ditype = genlDiEnum(gen, strnode, depth);
        else if (genlDiArmEnum(strnode))
            ditype = genlDiArm(gen, strnode, genlDiArmEnum(strnode), depth);
        else if (genlDiPlainStruct(gen, strnode)) {
            LLVMTypeRef lltype = strnode->llvmtype;
            LLVMMetadataRef difile = genlDiFile(gen, dcl);
            char spelled[512];
            const char *name = genlDiSpell(spelled, sizeof(spelled), dcl);
            // A struct reached again through its own fields names this forward declaration
            LLVMMetadataRef fwd = genlDiForward(gen, dcl, name, difile, strnode->linenbr, lltype);
            LLVMMetadataRef *members = memAllocBlk((strnode->fields.used + 1) * sizeof(LLVMMetadataRef));
            LLVMMetadataRef *memberp = members;
            INode **nodesp;
            uint32_t cnt;
            unsigned index = 0;
            for (nodelistFor(&strnode->fields, cnt, nodesp), ++index) {
                FieldDclNode *fld = (FieldDclNode *)*nodesp;
                LLVMMetadataRef fldtype = fld->tag == FieldDclTag && !fld->hop && fld->namesym
                    ? genlDiType(gen, fld->vtype, depth + 1) : NULL;
                if (fldtype == NULL)
                    continue;   // a field not described is left out of the members, not described wrongly
                LLVMTypeRef fldllvm = LLVMStructGetTypeAtIndex(lltype, index);
                *memberp++ = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL,
                    &fld->namesym->namestr, strlen(&fld->namesym->namestr), difile, fld->linenbr,
                    LLVMABISizeOfType(gen->datalayout, fldllvm) * 8,
                    LLVMABIAlignmentOfType(gen->datalayout, fldllvm) * 8,
                    LLVMOffsetOfElement(gen->datalayout, lltype, index) * 8, LLVMDIFlagZero, fldtype);
            }
            ditype = genlDiFinish(gen, dcl, fwd, LLVMDIBuilderCreateStructType(gen->dibuilder, NULL,
                name, strlen(name), difile, strnode->linenbr,
                LLVMABISizeOfType(gen->datalayout, lltype) * 8,
                LLVMABIAlignmentOfType(gen->datalayout, lltype) * 8, LLVMDIFlagZero, NULL,
                members, (unsigned)(memberp - members), 0, NULL, "", 0));
        }
        genlDiRemember(gen, dcl, ditype);
        return ditype;
    }
    case PtrTag:
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        char spelled[512];
        return genlDiRef(gen, dcl, genlDiSpell(spelled, sizeof(spelled), dcl), depth);
    }
    case TTupleTag:
    {
        // A tuple: a struct named as it is written, members '0', '1', ... at the offsets of its LLVM struct
        TupleNode *tuple = (TupleNode *)dcl;
        LLVMTypeRef lltype = genlType(gen, dcl);
        if (LLVMGetTypeKind(lltype) != LLVMStructTypeKind || LLVMIsOpaqueStruct(lltype)
            || LLVMCountStructElementTypes(lltype) != tuple->elems->used)
            return NULL;
        char spelled[512];
        const char *name = genlDiSpell(spelled, sizeof(spelled), dcl);
        LLVMMetadataRef difile = gen->difile;
        LLVMMetadataRef *members = memAllocBlk((tuple->elems->used + 1) * sizeof(LLVMMetadataRef));
        unsigned nmembers = 0;
        for (unsigned index = 0; index < tuple->elems->used; ++index) {
            LLVMMetadataRef elemtype = depth < GenDiDepthMax
                ? genlDiType(gen, nodesGet(tuple->elems, index), depth + 1) : NULL;
            if (elemtype == NULL)
                continue;   // an element not described is left out, as a struct's field is
            char elemname[16];
            snprintf(elemname, sizeof(elemname), "%u", index);
            LLVMTypeRef elemllvm = LLVMStructGetTypeAtIndex(lltype, index);
            members[nmembers++] = LLVMDIBuilderCreateMemberType(gen->dibuilder, NULL, elemname, strlen(elemname),
                difile, 0, LLVMABISizeOfType(gen->datalayout, elemllvm) * 8,
                LLVMABIAlignmentOfType(gen->datalayout, elemllvm) * 8,
                LLVMOffsetOfElement(gen->datalayout, lltype, index) * 8, LLVMDIFlagZero, elemtype);
        }
        return LLVMDIBuilderCreateStructType(gen->dibuilder, NULL, name, strlen(name), difile, 0,
            LLVMABISizeOfType(gen->datalayout, lltype) * 8, LLVMABIAlignmentOfType(gen->datalayout, lltype) * 8,
            LLVMDIFlagZero, NULL, members, nmembers, 0, NULL, "", 0);
    }
    case VectorTag:
    {
        // A SIMD vector: an array of its lanes with the vector flag, of the size and alignment LLVM gives
        // the whole (four floats take 16 bytes, three also 16). A mask of 'bool' lanes is not described:
        // its lanes are single bits, which no byte-sized lane type describes.
        INode *lane = vectorElemType(dcl);
        if (itypeGetTypeDcl(lane) == (INode *)boolType || depth >= GenDiDepthMax)
            return NULL;
        LLVMMetadataRef lanetype = genlDiType(gen, lane, depth + 1);
        if (lanetype == NULL)
            return NULL;
        LLVMTypeRef lltype = genlType(gen, dcl);
        LLVMMetadataRef range = LLVMDIBuilderGetOrCreateSubrange(gen->dibuilder, 0, (int64_t)vectorLanes(dcl));
        return LLVMDIBuilderCreateVectorType(gen->dibuilder, LLVMABISizeOfType(gen->datalayout, lltype) * 8,
            LLVMABIAlignmentOfType(gen->datalayout, lltype) * 8, lanetype, &range, 1);
    }
    case ArrayTag:
    {
        // A fixed array held by value: its elements' type, one subrange per dimension
        ArrayNode *anode = (ArrayNode *)dcl;
        if (anode->dimens == NULL)
            return NULL;
        LLVMMetadataRef elem = depth < GenDiDepthMax ? genlDiType(gen, arrayElemType((INode *)anode), depth + 1) : NULL;
        if (elem == NULL)
            return NULL;
        LLVMTypeRef lltype = genlType(gen, dcl);
        LLVMMetadataRef *ranges = memAllocBlk(anode->dimens->used * sizeof(LLVMMetadataRef));
        uint32_t cnt;
        INode **nodesp;
        unsigned used = 0;
        for (nodesFor(anode->dimens, cnt, nodesp)) {
            if ((*nodesp)->tag != ULitTag)
                return NULL;
            ranges[used++] = LLVMDIBuilderGetOrCreateSubrange(gen->dibuilder, 0, (int64_t)((ULitNode *)*nodesp)->uintlit);
        }
        return LLVMDIBuilderCreateArrayType(gen->dibuilder, LLVMABISizeOfType(gen->datalayout, lltype) * 8,
            LLVMABIAlignmentOfType(gen->datalayout, lltype) * 8, elem, ranges, used);
    }
    default:
        return NULL;
    }
}

// The variable 'var', held in 'slot' (its parameter or local stack slot), declared to
// the debugger at the builder's place. 'argno' is the 1-based place of a parameter, 0
// for a local.
void genlDiVar(GenState *gen, VarDclNode *var, LLVMValueRef slot, unsigned argno) {
    genlDiVarIn(gen, var, slot, argno, 0);
}

// As genlDiVar, but with 'deref' the slot holds a pointer to the variable's value, not
// the value: the declare says so (DW_OP_deref). Answers whether it declared anything
int genlDiVarIn(GenState *gen, VarDclNode *var, LLVMValueRef slot, unsigned argno, int deref) {
    if (!gen->opt->debuginfo || gen->opt->release || gen->opt->gpu || gen->inlinedepth > 0
        || gen->fn == NULL || var->namesym == NULL)
        return 0;
    LLVMMetadataRef scope = LLVMGetSubprogram(gen->fn);
    if (scope == NULL)
        return 0;
    LLVMMetadataRef ditype = genlDiType(gen, var->vtype, 0);
    if (ditype == NULL)
        return 0;
    char *name = &var->namesym->namestr;
    LLVMMetadataRef difile = genlDiFile(gen, (INode *)var);
    LLVMMetadataRef divar = argno
        ? LLVMDIBuilderCreateParameterVariable(gen->dibuilder, scope, name, strlen(name), argno, difile,
            var->linenbr, ditype, 1, LLVMDIFlagZero)
        : LLVMDIBuilderCreateAutoVariable(gen->dibuilder, scope, name, strlen(name), difile,
            var->linenbr, ditype, 1, LLVMDIFlagZero, 0);
    unsigned col = var->srcp && var->linep ? (unsigned)(var->srcp - var->linep) : 0;
    LLVMMetadataRef loc = LLVMDIBuilderCreateDebugLocation(gen->context, var->linenbr, col, scope, NULL);
    uint64_t derefop = 0x06;    // DW_OP_deref
    LLVMDIBuilderInsertDeclareRecordAtEnd(gen->dibuilder, slot, divar,
        LLVMDIBuilderCreateExpression(gen->dibuilder, deref? &derefop : NULL, deref? 1 : 0), loc,
        LLVMGetInsertBlock(gen->builder));
    return 1;
}

// A function's debug info type: its real one when its return type and every
// parameter's type are described, else the empty one
LLVMMetadataRef genlDiSubroutine(GenState *gen, LLVMMetadataRef difile, FnDclNode *fn) {
    if (!gen->opt->release && !gen->opt->gpu && fn->vtype && fn->vtype->tag == FnSigTag) {
        FnSigNode *fnsig = (FnSigNode *)fn->vtype;
        uint32_t cnt;
        INode **nodesp;
        LLVMMetadataRef *types = memAllocBlk((fnsig->parms->used + 1) * sizeof(LLVMMetadataRef));
        unsigned used = 0;
        // The return type first, NULL for a function returning nothing
        if (itypeGetTypeDcl(fnsig->rettype)->tag == VoidTag)
            types[used++] = NULL;
        else if ((types[used] = genlDiType(gen, fnsig->rettype, 0)) != NULL)
            ++used;
        if (used > 0) {
            for (nodesFor(fnsig->parms, cnt, nodesp)) {
                if ((*nodesp)->tag != VarDclTag
                    || (types[used] = genlDiType(gen, ((VarDclNode *)*nodesp)->vtype, 0)) == NULL) {
                    used = 0;
                    break;
                }
                ++used;
            }
        }
        if (used > 0)
            return LLVMDIBuilderCreateSubroutineType(gen->dibuilder, difile, types, used, LLVMDIFlagZero);
    }
    return LLVMDIBuilderCreateSubroutineType(gen->dibuilder, difile, NULL, 0, 0);
}

// Which borrow does a parameter of this type take, as far as LLVM's 'noalias'
// is concerned: 1 a borrow, thin or a slice, of unique permission (no other live
// reference reaches what it points at), 2 one of immutable permission whose
// pointee holds no atomic inline (nobody writes it; an atomic is written through
// an immutable borrow by design, as Rust's UnsafeCell is), 0 anything else:
// shared-mutable and read-only borrows, which others may change, an owning or
// virtual reference, a pointer, a value, a lock's guard
static int genlBorrowKind(GenState *gen, INode *parmtype) {
    if (gen->opt->no_noalias || gen->opt->gpu)
        return 0;
    INode *type = itypeGetTypeDcl(parmtype);
    if (type->tag != RefTag && type->tag != ArrayRefTag)
        return 0;
    RefNode *ref = (RefNode*)type;
    if (ref->region && regionIsRegionRef(ref->region))
        return 0;
    INode *perm = itypeGetTypeDcl(ref->perm);
    if (perm == (INode*)uniPerm)
        return 1;
    if (perm == (INode*)immPerm && !permIsLock(perm) && !itypeHoldsAtomic(ref->vtexp))
        return 2;
    return 0;
}

// Is a borrowed parameter of this type a slice, a pointer with a count?
static int genlBorrowFat(INode *parmtype) {
    INode *type = itypeGetTypeDcl(parmtype);
    return type->tag == ArrayRefTag || refIsFat((RefNode*)type);
}

// Is this a type's 'final', or a drop: a function that runs the deaths of what
// its 'self' holds?
static int genlRunsDeaths(FnDclNode *fnnode) {
    return fnnode->namesym == finalName || fnnode->overloadsym == finalName
        || fnnode->namesym == enumFinalName || fnnode->namesym == typeDropName;
}

// Tell LLVM what the permissions of a function's borrowed parameters already
// say: nobody else reaches what a unique borrow points at ('noalias'), nobody
// writes what an immutable one does ('noalias readonly'), and neither is null.
// Not 'noalias' on the 'self' of a 'final' or a drop (genlRunsDeaths): the
// deaths they run may reach it by another pointer or reference.
// Only a function with Cone's own convention: not a C-named one, whose caller
// is C, and not a split method, whose first half hands its parameters on to
// the halves after it. Called where the symbol is made (genlGloFnName);
// 'dereferenceable' needs the pointee's layout and is added with the body
// (genlFn), since a pointee is generated later than the signature.
static void genlBorrowAttrs(GenState *gen, FnDclNode *glofn, LLVMValueRef fn) {
    if (genlIsCAbiFn(glofn) || glofn->vtype->tag != FnSigTag || awaitSplitOf(glofn))
        return;
    FnSigNode *fnsig = (FnSigNode*)glofn->vtype;
    uint32_t cnt;
    INode **nodesp;
    unsigned idx = 1;
    for (nodesFor(fnsig->parms, cnt, nodesp)) {
        INode *parmtype = ((IExpNode*)*nodesp)->vtype;
        int kind = genlBorrowKind(gen, parmtype);
        if (kind && genlBorrowFat(parmtype)) {
            // A slice is passed as its pointer and its count (genlAggCopies),
            // which puts 'noalias' on the pointer; 'nonnull' not with it, since
            // an empty slice's pointer may be null. Only a '&uni' slice: 'noalias
            // readonly' on an '&imm' one (a '&str') slowed fasta by 6% (measured
            // 31 Oct 2026), and nothing measured gains from it
            if (kind == 1)
                LLVMAddAttributeAtIndex(fn, idx, LLVMCreateStringAttribute(gen->context, GenlSliceBorrow,
                    (unsigned)strlen(GenlSliceBorrow), "uni", 3));
        }
        else if (kind) {
            if (idx != 1 || !genlRunsDeaths(glofn))
                LLVMAddAttributeAtIndex(fn, idx, LLVMCreateEnumAttribute(gen->context,
                    LLVMGetEnumAttributeKindForName("noalias", 7), 0));
            LLVMAddAttributeAtIndex(fn, idx, LLVMCreateEnumAttribute(gen->context,
                LLVMGetEnumAttributeKindForName("nonnull", 7), 0));
            if (kind == 2)
                LLVMAddAttributeAtIndex(fn, idx, LLVMCreateEnumAttribute(gen->context,
                    LLVMGetEnumAttributeKindForName("readonly", 8), 0));
        }
        ++idx;
    }
}

// The 'dereferenceable' half of genlBorrowAttrs, for the function whose body is
// being generated: the pointee's whole size, when it has one
static void genlBorrowDeref(GenState *gen, FnDclNode *fnnode) {
    if (genlIsCAbiFn(fnnode) || awaitSplitOf(fnnode))
        return;
    FnSigNode *fnsig = (FnSigNode*)fnnode->vtype;
    uint32_t cnt;
    INode **nodesp;
    unsigned idx = 1;
    for (nodesFor(fnsig->parms, cnt, nodesp)) {
        INode *parmtype = ((IExpNode*)*nodesp)->vtype;
        if (genlBorrowKind(gen, parmtype) && !genlBorrowFat(parmtype)) {
            LLVMTypeRef pointee = genlType(gen, ((RefNode*)itypeGetTypeDcl(parmtype))->vtexp);
            if (LLVMTypeIsSized(pointee)) {
                unsigned long long size = LLVMStoreSizeOfType(gen->datalayout, pointee);
                if (size > 0)
                    LLVMAddAttributeAtIndex(fnnode->llvmvar, idx, LLVMCreateEnumAttribute(gen->context,
                        LLVMGetEnumAttributeKindForName("dereferenceable", 15), size));
                // The pointee's ABI alignment too: LLVM hoists a load past a
                // conditional exit only if it is safe to speculate, which needs
                // the alignment as well as the size (measured 5 Nov 2026: a
                // matmul over '&imm, &imm, &uni List' 2.8 s without, 0.87 s with)
                unsigned abialign = LLVMABIAlignmentOfType(gen->datalayout, pointee);
                // Capped at 16, the alignment the heap gives (core's RawBlocks
                // does not yet act on a request past 16), so a type aligned
                // past that, such as Vector[f32, 8], does not claim what a
                // block holding it may not have
                if (abialign > 16)
                    abialign = 16;
                if (size > 0 && abialign > 0)
                    LLVMAddAttributeAtIndex(fnnode->llvmvar, idx, LLVMCreateEnumAttribute(gen->context,
                        LLVMGetEnumAttributeKindForName("align", 5), abialign));
            }
        }
        ++idx;
    }
}

// Generate LLVMValueRef for a global function
void genlGloFnName(GenState *gen, FnDclNode *glofn) {
    // Do not generate inline functions
    if (glofn->flags & FlagInline)
        return;

    // A candidate is reached both by its own namespace entry and through the
    // overload set it joins, so only generate its symbol the first time
    if (glofn->llvmvar)
        return;
    genlUnmadeDefect(glofn);

    // Add function to the module
    if (glofn->value == NULL || glofn->value->tag != IntrinsicTag) {
        // Typing the signature can declare this very function. A method that
        // fills a slot of a trait and takes a virtual reference to that trait
        // builds the trait's vtable here, and the vtable asks for the symbol of
        // every method in its slots, this one included. Declaring it a second
        // time would leave that first declaration bodiless in the vtable.
        LLVMTypeRef fntype = genlFnDclType(gen, glofn);
        if (glofn->llvmvar)
            return;
        char symbol[2048];
        nameSymbol(symbol, (INode*)glofn);
        // The program's own 'main' is called by the entry the compiler builds,
        // which is the one named 'main' (genlEntry)
        if (genlIsEntryMain(gen, glofn, symbol)) {
            // both checks report
            int parmsok = genlEntryMainParmsOk(glofn);
            if (genlEntryMainReturnOk(glofn) && parmsok) {
                strcpy(symbol, EntryMainSymbol);
                gen->entrymain = glofn;
            }
        }
        if (genlIsVoidMain(glofn, symbol)) {
            unsigned parmcnt = LLVMCountParamTypes(fntype);
            LLVMTypeRef *parmtypes = memAllocBlk((parmcnt ? parmcnt : 1) * sizeof(LLVMTypeRef));
            LLVMGetParamTypes(fntype, parmtypes);
            fntype = LLVMFunctionType(LLVMInt32TypeInContext(gen->context), parmtypes, parmcnt, LLVMIsFunctionVarArg(fntype));
        }
        glofn->llvmvar = LLVMAddFunction(gen->module, symbol, fntype);
        genlCAbiDeclare(gen, glofn, glofn->llvmvar);
        genlBorrowAttrs(gen, glofn, glofn->llvmvar);
        // '@noalias': the pointer returned is a fresh allocation. Honors --no-noalias
        if ((glofn->dclinfo.facts & DclNoAlias) && LLVMGetTypeKind(LLVMGetReturnType(fntype)) != LLVMPointerTypeKind)
            errorMsgNode((INode*)glofn, ErrorNoAliasAttr, "'@noalias' says the pointer a function returns is a fresh block, "
                "so the function must return a pointer or a thin reference: this one returns neither.");
        else if ((glofn->dclinfo.facts & DclNoAlias) && !gen->opt->no_noalias && !gen->opt->gpu)
            LLVMAddAttributeAtIndex(glofn->llvmvar, LLVMAttributeReturnIndex, LLVMCreateEnumAttribute(gen->context,
                LLVMGetEnumAttributeKindForName("noalias", 7), 0));
        GenlDefinition defined = genlDefinition(gen, (INode*)glofn);
        genlLinkage(glofn->llvmvar, (INode*)glofn, defined);
        genlClaimSymbol(gen, (INode*)glofn, glofn->llvmvar, defined, symbol);
        // A function returning 'Never' does not return, which lets LLVM take
        // every path into a call to it as cold and end the path there
        if (glofn->vtype->tag == FnSigTag && itypeIsNever(((FnSigNode*)glofn->vtype)->rettype)
            && LLVMIsAFunction(glofn->llvmvar))
            genlFnAttr(gen, glofn->llvmvar, "noreturn");

        // Add metadata on implemented functions (debug mode only). Implemented
        // HERE: an imported module's function has a body in the IR and is only a
        // declaration in this object, and LLVM's verifier rejects a declaration
        // carrying a subprogram
        if (gen->opt->debuginfo && defined != GenlDeclared) {
            char *fnname = glofn->namesym? &glofn->namesym->namestr : "";
            // A closure's function is the '()' of its hidden struct: a person sets a
            // breakpoint on it, and reads it in a backtrace, as 'closure'
            if (glofn->closure)
                fnname = "closure";
            LLVMMetadataRef difile = genlDiFile(gen, (INode*)glofn);
            LLVMMetadataRef fntype = genlDiSubroutine(gen, difile, glofn);
            LLVMMetadataRef sp = LLVMDIBuilderCreateFunction(gen->dibuilder, difile,
                fnname, strlen(fnname), NULL, 0,
                difile, glofn->linenbr, fntype, 0, 1, glofn->linenbr, LLVMDIFlagPublic, 0);
            LLVMSetSubprogram(glofn->llvmvar, sp);
        }
    }
}

void genlGlobalSyms(GenState *gen, INode *node);

// Generate the global symbols for one instance of a generic type. Each method
// is owned by the instance, so its symbol reads as the instance then the
// method, and it is defined by whichever module owns the generic. An instance
// of a generic trait or enum splits its members as a non-generic one does: its
// methods belong to the implementers, its static functions to itself, and
// genlGlobalImpl generates their bodies.
// A member of an instance whose members wait for a use (structMembersUse), which no
// use has checked: it is not generated. One checked some other way (a vtable
// slot, say) is generated like any other.
static int genlMemberUnchecked(INode *type, INode *member) {
    // Nor is an instance's method, or a default's copy, whose body nothing referred
    // to (ir/stmt/fnbody.h). A generic one is only ever its instances, made with their bodies
    if (fnBodyUnmade(member) && ((FnDclNode*)member)->genericinfo == NULL)
        return 1;
    return structMembersLazy(type) && !(member->flags & TypeChecked);
}

// A reference to a method whose body was never made is the compiler's own fault:
// it has nothing right to generate (ir/stmt/fnbody.h)
void genlUnmadeDefect(FnDclNode *fn) {
    // (An imported actor's method is its package's to define: only its symbol is used here)
    if (fn->later && !fnBodyImportedUnchecked(fn))
        errorExit(ExitError, "Compiler defect: method '%s' is referred to, but its body was never made (--allmethods makes every body).",
            fn->namesym ? &fn->namesym->namestr : "");
}

// A trait's member that no object defines: a method (a requirement has no body, and
// a default was cloned into each implementer, which owns the copy), or a static
// requirement with no body, which has nothing to define or call. A static with a
// default body is the trait's own and is generated. A real reference to a bodiless
// static still names its symbol lazily (genlFnSym). An enum's method over the whole
// enum is its own.
static int genlTraitSkips(int istrait, INode *member) {
    if (!istrait)
        return 0;
    if ((member->flags & FlagMethFld) && !structIsWholeEnumMethod(member))
        return 1;
    return member->tag == FnDclTag && ((FnDclNode*)member)->value == NULL;
}

static void genlGenericInstanceSyms(GenState *gen, INode *instance) {
    if (instance->tag != StructTag)
        return;
    int istrait = instance->flags & TraitType;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&((INsTypeNode*)instance)->nodelist, cnt, nodesp)) {
        if (genlTraitSkips(istrait, *nodesp))
            continue;
        if (genlMemberUnchecked(instance, *nodesp))
            continue;
        genlGlobalSyms(gen, *nodesp);
    }
}

// Generate module or type global symbols
void genlGlobalSyms(GenState *gen, INode *node) {
    // Handle type nodes
    if (isTypeNode(node)) {
        // An extension's copies of its base's variants are reachable only
        // through it, as a generic's instances are through memonodes. A generic
        // extension's copies are templates, and this reaches their instances.
        if (node->tag == StructTag) {
            uint32_t copies = structEnumCopyCount((StructNode*)node);
            uint32_t pos;
            for (pos = 0; pos < copies; ++pos)
                genlGlobalSyms(gen, nodesGet(((StructNode*)node)->derived, pos));
        }
        // A generic type is a symbol only through its instantiations, exactly as
        // a generic function is: its own methods are uncloned templates with a
        // type parameter for a receiver, and nothing can be generated for them.
        // The instances live in memonodes and are reachable no other way, so
        // without this a method of a generic struct got no symbol at all and the
        // call to it loaded a null function.
        if (node->tag == StructTag && ((StructNode*)node)->genericinfo) {
            Nodes *memonodes = ((StructNode*)node)->genericinfo->memonodes;
            if (memonodes == NULL)
                return;
            uint32_t cnt;
            INode **nodesp;
            for (nodesFor(memonodes, cnt, nodesp)) {
                ++nodesp; --cnt;  // memonodes holds pairs: the call, then what it instantiated
                genlGenericInstanceSyms(gen, *nodesp);
            }
            return;
        }
        // For types with a namespace, let's do its nodes too
        if (isMethodType(node)) {
            INsTypeNode *tnode = (INsTypeNode*)node;
            INode **nodesp;
            uint32_t cnt;
            int istrait = node->tag == StructTag && (node->flags & TraitType);
            for (nodelistFor(&tnode->nodelist, cnt, nodesp)) {
                if (genlMemberUnchecked(node, *nodesp))
                    continue;
                // A trait's methods are not its own to generate: a requirement has
                // no body, and a default was cloned into each implementer, which
                // owns and names the copy. Its static functions are its own --
                // nothing inherits or dispatches them -- so they are generated
                // here or nowhere, and 'Trait.name()' loaded a null without this.
                // (an enum's method over the whole enum, 'self: &Lamp', is its own)
                if (genlTraitSkips(istrait, *nodesp))
                    continue;
                genlGlobalSyms(gen, *nodesp);
            }
        }
        return;
    }

    switch (node->tag) {
    case VarDclTag:
        genlGloVarName(gen, (VarDclNode *)node);
        break;
    case FnDclTag:
        if (((FnDclNode*)node)->genericinfo) {
            // A generic is only ever a symbol through its instantiations, and a
            // generic this compilation unit never called has none: memonodes is
            // still the null it was created as.
            Nodes *memonodes = ((FnDclNode*)node)->genericinfo->memonodes;
            if (memonodes == NULL)
                break;
            uint32_t cnt;
            INode **nodesp;
            for (nodesFor(memonodes, cnt, nodesp)) {
                ++nodesp; --cnt;
                genlGloFnName(gen, (FnDclNode *)*nodesp);
            }
        }
        else
            genlGloFnName(gen, (FnDclNode *)node);
        break;
    // An overload name has no symbol of its own. Each of its candidates is also
    // a node of the module or type that owns it, and is named there: a public
    // name holds only public candidates (fnOverloadDclAdd), and a private name
    // is filtered along with its private candidates.
    case FnOverloadDclTag:
    // A macro expands where it is used and leaves no symbol behind
    case MacroDclTag:
    // An alias is a binding and not a declaration, so it emits nothing: what it
    // stands for is named where that is declared
    case AliasDclTag:
        break;
    }
}

// Generate module or type implementation (e.g., function blocks)
void genlGlobalImpl(GenState *gen, INode *node) {
    // Handle type nodes
    if (isTypeNode(node)) {
        // As in genlGlobalSyms: an extension's copies are reached through it
        if (node->tag == StructTag) {
            uint32_t copies = structEnumCopyCount((StructNode*)node);
            uint32_t pos;
            for (pos = 0; pos < copies; ++pos)
                genlGlobalImpl(gen, nodesGet(((StructNode*)node)->derived, pos));
        }
        // As in genlGlobalSyms: a generic type has bodies to generate only in
        // its instances, which are reachable through memonodes alone
        if (node->tag == StructTag && ((StructNode*)node)->genericinfo) {
            Nodes *memonodes = ((StructNode*)node)->genericinfo->memonodes;
            if (memonodes == NULL)
                return;
            uint32_t cnt;
            INode **nodesp;
            for (nodesFor(memonodes, cnt, nodesp)) {
                ++nodesp; --cnt;  // memonodes holds pairs: the call, then what it instantiated
                genlGlobalImpl(gen, *nodesp);
            }
            return;
        }
        // For types with a namespace, let's do its nodes too. Same split as
        // genlGlobalSyms: a trait's methods belong to its implementers, its
        // static functions to itself.
        if (isMethodType(node)) {
            INsTypeNode *tnode = (INsTypeNode*)node;
            INode **nodesp;
            uint32_t cnt;
            int istrait = node->tag == StructTag && (node->flags & TraitType);
            for (nodelistFor(&tnode->nodelist, cnt, nodesp)) {
                if (genlMemberUnchecked(node, *nodesp))
                    continue;
                if (genlTraitSkips(istrait, *nodesp))
                    continue;
                genlGlobalImpl(gen, *nodesp);
            }
        }
        return;
    }

    switch (node->tag) {
    case VarDclTag:
        genlGloVar(gen, (VarDclNode*)node);
        break;

    case FnDclTag:
        if (((FnDclNode*)node)->genericinfo) {
            // As above: an uninstantiated generic has no memonodes to generate
            Nodes *memonodes = ((FnDclNode*)node)->genericinfo->memonodes;
            if (memonodes == NULL)
                break;
            uint32_t cnt;
            INode **nodesp;
            for (nodesFor(memonodes, cnt, nodesp)) {
                ++nodesp; --cnt;
                genlFn(gen, (FnDclNode*)*nodesp);
            }
        }
        else if (((FnDclNode*)node)->value) {
            genlFn(gen, (FnDclNode*)node);
        }
        break;

    case ImportTag:
    case FieldDclTag:
    case MacroDclTag:
    case ConstDclTag:
    // An overload name has no implementation of its own to generate
    case FnOverloadDclTag:
    // Nor has an alias: it is a binding, and what it stands for is generated
    // wherever that is declared
    case AliasDclTag:
    // Nor has a module trait: a requirement has no body, and each default is
    // generated as the copy each conforming module owns (modTraitConform)
    case ModTraitTag:
        break;

    default:
        errorUnreachable(node, "a module-level declaration code generation has no case for");
        break;
    }
}

// Define every instance of a generic that a module this object does not
// generate has: an imported package's generic, instantiated by this compile.
// The package cannot know which instances its importers make, so it has none
// for them to link against, and the importer defines each one it uses from the
// body its include file carries (genlIsDefinedHere). A private generic counts
// too -- a public generic's body may instantiate it -- and the symbol pass skips
// an imported module's private names, so an instance is named here if nothing
// named it yet. Walks a module's node as genlGlobalImpl does, but generates
// only instances.
static void genlImportedInstances(GenState *gen, INode *node) {
    if (isTypeNode(node)) {
        if (node->tag != StructTag)
            return;
        StructNode *strnode = (StructNode*)node;
        uint32_t copies = structEnumCopyCount(strnode);
        uint32_t pos;
        for (pos = 0; pos < copies; ++pos)
            genlImportedInstances(gen, nodesGet(strnode->derived, pos));
        INode **nodesp;
        uint32_t cnt;
        if (strnode->genericinfo) {
            Nodes *memonodes = strnode->genericinfo->memonodes;
            if (memonodes == NULL)
                return;
            for (nodesFor(memonodes, cnt, nodesp)) {
                ++nodesp; --cnt;  // memonodes holds pairs: the call, then what it instantiated
                genlGenericInstanceSyms(gen, *nodesp);
                genlGlobalImpl(gen, *nodesp);
            }
            return;
        }
        // A generator's struct is made again by every object that uses it, from
        // the text of the declaration an include file carries, so its methods
        // are defined here whoever's module it is in (dclIsInstance). A 'yields'
        // closure's struct is a closure's, below
        if (yieldAny() && yieldGenOfStruct(node) && !closureOfStruct(node)) {
            genlGenericInstanceSyms(gen, node);
            genlGlobalImpl(gen, node);
            return;
        }
        // A closure written in an expanded body, the same (closure.h)
        ClosureInfo *closure = closureOfStruct(node);
        if (closure && closure->expanded) {
            genlGenericInstanceSyms(gen, node);
            genlGlobalImpl(gen, node);
            return;
        }
        // A non-generic type's generic methods
        int istrait = node->flags & TraitType;
        for (nodelistFor(&strnode->nodelist, cnt, nodesp)) {
            if (genlTraitSkips(istrait, *nodesp))
                continue;
            genlImportedInstances(gen, *nodesp);
        }
        return;
    }
    if (node->tag == FnDclTag && ((FnDclNode*)node)->genericinfo) {
        Nodes *memonodes = ((FnDclNode*)node)->genericinfo->memonodes;
        if (memonodes == NULL)
            return;
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(memonodes, cnt, nodesp)) {
            ++nodesp; --cnt;
            genlGloFnName(gen, (FnDclNode*)*nodesp);
            genlFn(gen, (FnDclNode*)*nodesp);
        }
    }
}

// The program's stitched init and final [Jon 23 Sep]. Each module declares only
// its own portion, and this object's view of the program is stitched into two
// functions: one calling every module's 'init' in the module order, each module
// after everything it depends on and the root last, and one calling every
// module's finalizer in exactly the reverse, the root first. A module with
// neither gets no call. The order is pgm->initorder (pgmModuleOrder), and a
// module this object does not generate -- another package, reached through its
// include file -- is called by its symbol, which its own object exports
// (dclIsExported). The functions are this object's own, internal, and made
// only when a call asks for one: the program's entry (genlEntry), and any
// 'initAll()' or 'finalAll()' a program still writes itself. The two share a
// flag, "live": the init runs only on a program that is not live, the final
// only on one that is, and each flips it as its first act. So the entry and a
// program that calls them too do not run anything twice, while a program that
// finalizes and initializes again runs both again.
LLVMValueRef genlStitchFn(GenState *gen, int16_t intrinsic) {
    int which = intrinsic == InitAllIntrinsic ? 0 : 1;
    if (gen->stitch[which] == NULL) {
        LLVMTypeRef fntype = LLVMFunctionType(LLVMVoidTypeInContext(gen->context), NULL, 0, 0);
        gen->stitch[which] = LLVMAddFunction(gen->module, which == 0 ? "cone.initAll" : "cone.finalAll", fntype);
        genlLinkage(gen->stitch[which], NULL, GenlDefined);
    }
    return gen->stitch[which];
}

// Is this module's 'init' run by the C runtime as its object loads, rather than
// by a stitched init? A module reached by its C names is reached by the linker,
// not by an import, so no program's compile need know of it: the object that
// holds it registers its 'init' as a static constructor (genlCtors), and the
// stitched init of a program that does import it leaves the call out. A target
// with no C runtime to start it (WebAssembly, a GPU) keeps the stitched call.
static int genlInitByCtor(GenState *gen, ModuleNode *mod) {
    return (mod->dclinfo.facts & DclCName) && mod->initfn != NULL && !gen->opt->wasm && !gen->opt->gpu;
}

// The static constructor of the C-named modules this object defines: one
// function calling each such module's 'init' in the module order, which the
// C runtime runs before 'main' (llvm.global_ctors). The priority puts it ahead
// of constructors of the default priority, as the stitched init is ahead of
// the program, so that a runtime's init such as conestd's is the first Cone
// code to run.
static void genlCtors(GenState *gen) {
    Nodes *order = gen->pgm->initorder;
    uint32_t pos;
    LLVMValueRef fn = NULL;
    LLVMBuilderRef builder = NULL;
    for (pos = 0; pos < order->used; ++pos) {
        ModuleNode *mod = (ModuleNode*)nodesGet(order, pos);
        if (!genlInitByCtor(gen, mod) || !(mod->flags & FlagGenMod) || mod->initfn->value == NULL)
            continue;
        if (fn == NULL) {
            LLVMTypeRef fntype = LLVMFunctionType(LLVMVoidTypeInContext(gen->context), NULL, 0, 0);
            fn = LLVMAddFunction(gen->module, "cone.ctor", fntype);
            genlLinkage(fn, NULL, GenlDefined);
            genlComdat(gen, fn);
            builder = LLVMCreateBuilderInContext(gen->context);
            LLVMPositionBuilderAtEnd(builder, LLVMAppendBasicBlockInContext(gen->context, fn, "entry"));
        }
        if (mod->initfn->llvmvar == NULL)
            genlGloFnName(gen, mod->initfn);
        LLVMBuildCall2(builder, genlType(gen, mod->initfn->vtype), mod->initfn->llvmvar, NULL, 0, "");
    }
    if (fn == NULL)
        return;
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);

    LLVMContextRef context = gen->context;
    LLVMTypeRef i32type = LLVMInt32TypeInContext(context);
    LLVMTypeRef ptrtype = LLVMPointerTypeInContext(context, 0);
    LLVMTypeRef fields[3] = { i32type, ptrtype, ptrtype };
    LLVMTypeRef entrytype = LLVMStructTypeInContext(context, fields, 3, 0);
    LLVMValueRef values[3] = { LLVMConstInt(i32type, 1000, 0), fn, LLVMConstNull(ptrtype) };
    LLVMValueRef entry = LLVMConstStructInContext(context, values, 3, 0);
    LLVMValueRef ctors = LLVMAddGlobal(gen->module, LLVMArrayType(entrytype, 1), "llvm.global_ctors");
    LLVMSetLinkage(ctors, LLVMAppendingLinkage);
    LLVMSetInitializer(ctors, LLVMConstArray(entrytype, &entry, 1));
}

static void genlStitch(GenState *gen, int which) {
    LLVMValueRef fn = gen->stitch[which];
    if (fn == NULL)
        return;
    genlComdat(gen, fn);
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(gen->context);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(gen->context, fn, "entry");
    LLVMPositionBuilderAtEnd(builder, entry);
    // The flag has three states: 0 never live, 1 live, 2 finished. The program
    // is live between its init and its final. A call that finds it already in
    // the state it asks for returns at once: the init's swap or the final's
    // compare-exchange is the call's first instruction, so the second of two
    // calls (the entry's and the program's own, or two threads') does nothing.
    // Init runs once per process [Jon 6 Nov]: an init that finds the program
    // finished panics (cone_panicInitAgain). A final that finds the program
    // never live does nothing and leaves it so. A final with no init in this
    // object to set the flag always runs.
    if (which == 0 || gen->stitch[0] != NULL) {
        LLVMTypeRef flagtype = LLVMInt8TypeInContext(gen->context);
        LLVMValueRef flag = LLVMGetNamedGlobal(gen->module, "cone.live");
        if (flag == NULL) {
            flag = LLVMAddGlobal(gen->module, flagtype, "cone.live");
            LLVMSetInitializer(flag, LLVMConstInt(flagtype, 0, 0));
            LLVMSetLinkage(flag, LLVMInternalLinkage);
        }
        LLVMBasicBlockRef run = LLVMAppendBasicBlockInContext(gen->context, fn, "run");
        LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(gen->context, fn, "done");
        LLVMBasicBlockRef again = which == 0 ? LLVMAppendBasicBlockInContext(gen->context, fn, "again") : NULL;
        if (which == 0) {
            LLVMValueRef before = LLVMBuildAtomicRMW(builder, LLVMAtomicRMWBinOpXchg, flag,
                LLVMConstInt(flagtype, 1, 0), LLVMAtomicOrderingSequentiallyConsistent, 0);
            LLVMBasicBlockRef notnew = LLVMAppendBasicBlockInContext(gen->context, fn, "notnew");
            LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntEQ, before,
                LLVMConstInt(flagtype, 0, 0), ""), run, notnew);
            LLVMPositionBuilderAtEnd(builder, notnew);
            LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntEQ, before,
                LLVMConstInt(flagtype, 1, 0), ""), done, again);
        }
        else {
            LLVMValueRef swap = LLVMBuildAtomicCmpXchg(builder, flag, LLVMConstInt(flagtype, 1, 0),
                LLVMConstInt(flagtype, 2, 0), LLVMAtomicOrderingSequentiallyConsistent,
                LLVMAtomicOrderingSequentiallyConsistent, 0);
            LLVMBuildCondBr(builder, LLVMBuildExtractValue(builder, swap, 1, ""), run, done);
        }
        LLVMPositionBuilderAtEnd(builder, done);
        LLVMBuildRetVoid(builder);
        if (again != NULL) {
            // A stand-in site: the report names no source file. It still prints as
            // "panic at :0:" because every conestd panic entry (cone_panic, which
            // cone_panicAlloc also ends in) always prints file:line, and a site-less
            // path would need a new public name in conestd [design chat 12 Nov].
            INode site;
            memset(&site, 0, sizeof(site));
            LLVMBuilderRef saved = gen->builder;
            LLVMPositionBuilderAtEnd(builder, again);
            gen->builder = builder;
            genlPanic(gen, &site, PanicInitAgain, NULL);
            gen->builder = saved;
        }
        LLVMPositionBuilderAtEnd(builder, run);
    }
    Nodes *order = gen->pgm->initorder;
    uint32_t count = order->used;
    uint32_t pos;
    // The final tells the actors package, where the program has it, that 'main'
    // has returned (its 'programReturned', a seam only this call reaches, as
    // 'startAwait' is only the generated code's): after the final has been claimed,
    // before any module's final runs. The runtime counts the awaits a final
    // abandons from its first quiet after this. Its own lookup, not
    // actorRuntimeNames: the seams are bound only where a module declares an
    // actor or awaits, and a program whose 'main' only waits on a package that does
    // has no module with one
    if (which == 1) {
        for (pos = 0; pos < count; ++pos) {
            ModuleNode *mod = (ModuleNode*)nodesGet(order, pos);
            if (mod->tag != ModuleTag || mod->namesym == NULL || strcmp(&mod->namesym->namestr, "actors") != 0)
                continue;
            INode *seam = namespaceFind(&mod->namespace, nametblFind("programReturned", 15));
            if (seam == NULL || seam->tag != FnDclTag || ((FnDclNode*)seam)->dclinfo.owner != (INode*)mod)
                continue;
            FnDclNode *returned = (FnDclNode*)seam;
            if (returned->llvmvar == NULL)
                genlGloFnName(gen, returned);
            LLVMBuildCall2(builder, genlType(gen, returned->vtype), returned->llvmvar, NULL, 0, "");
            break;
        }
    }
    for (pos = 0; pos < count; ++pos) {
        ModuleNode *mod = (ModuleNode*)nodesGet(order, which == 0 ? pos : count - 1 - pos);
        FnDclNode *lifefn = which == 0 ? mod->initfn : mod->finalfn;
        if (lifefn == NULL || (which == 0 && genlInitByCtor(gen, mod)))
            continue;
        if (lifefn->llvmvar == NULL)
            genlGloFnName(gen, lifefn);
        LLVMBuildCall2(builder, genlType(gen, lifefn->vtype), lifefn->llvmvar, NULL, 0, "");
    }
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
}

// The program's entry [Jon 23 Sep]: the C 'main' the runtime calls, built by the
// compiler round the program's own 'main' (which has another symbol,
// EntryMainSymbol). It runs the stitched init, so every module's 'init' has run
// in dependency order before the program's code, calls the program's 'main'
// with the arguments C gave it, runs the stitched final, and returns what
// 'main' returned as the exit status. A panic, or a call to C's 'exit', ends
// the process without reaching the final. A 'main' returning a Result is
// called through the function type check gave it (propagateMainEntry), which
// prints its error and answers the exit status.
static void genlEntry(GenState *gen) {
    FnDclNode *mainfn = gen->entrymain;
    if (mainfn == NULL || mainfn->llvmvar == NULL || LLVMGetNamedFunction(gen->module, "main"))
        return;
    FnDclNode *standin = propagateMainEntry(mainfn);
    if (standin != NULL) {
        if (standin->llvmvar == NULL)
            return;
        mainfn = standin;
    }
    LLVMContextRef context = gen->context;
    LLVMTypeRef i32type = LLVMInt32TypeInContext(context);
    LLVMTypeRef cparms[2] = { i32type, LLVMPointerTypeInContext(context, 0) };
    LLVMValueRef entry = LLVMAddFunction(gen->module, "main", LLVMFunctionType(i32type, cparms, 2, 0));
    genlComdat(gen, entry);
    LLVMBuilderRef builder = LLVMCreateBuilderInContext(context);
    LLVMPositionBuilderAtEnd(builder, LLVMAppendBasicBlockInContext(context, entry, "entry"));
    // The program's 'main' is a single-call function that a release build
    // inlines here. An entry with no subprogram would drop the inlined code's
    // lines and names, which is all of a small program
    if (gen->opt->debuginfo) {
        LLVMMetadataRef difile = genlDiFile(gen, (INode*)mainfn);
        LLVMMetadataRef sptype = LLVMDIBuilderCreateSubroutineType(gen->dibuilder, difile, NULL, 0, 0);
        LLVMMetadataRef sp = LLVMDIBuilderCreateFunction(gen->dibuilder, difile,
            "main", 4, "main", 4, difile, mainfn->linenbr, sptype, 0, 1, mainfn->linenbr, LLVMDIFlagPublic, 0);
        LLVMSetSubprogram(entry, sp);
        LLVMSetCurrentDebugLocation2(builder,
            LLVMDIBuilderCreateDebugLocation(context, mainfn->linenbr, 0, sp, NULL));
    }

    LLVMValueRef initfn = genlStitchFn(gen, InitAllIntrinsic);
    LLVMValueRef finalfn = genlStitchFn(gen, FinalAllIntrinsic);
    LLVMBuildCall2(builder, LLVMGlobalGetValueType(initfn), initfn, NULL, 0, "");

    // 'main' takes nothing, or C's argc and argv; a 'main' returning nothing is
    // generated returning 0 (genlIsVoidMain)
    LLVMTypeRef maintype = LLVMGlobalGetValueType(mainfn->llvmvar);
    LLVMValueRef args[2] = { LLVMGetParam(entry, 0), LLVMGetParam(entry, 1) };
    unsigned argcnt = LLVMCountParamTypes(maintype);
    LLVMValueRef result = LLVMBuildCall2(builder, maintype, mainfn->llvmvar, args, argcnt, "");
    LLVMTypeRef rettype = LLVMGetReturnType(maintype);
    if (LLVMGetTypeKind(rettype) == LLVMIntegerTypeKind)
        result = LLVMBuildIntCast2(builder, result, i32type, 0, "");
    else
        result = LLVMConstInt(i32type, 0, 0);

    LLVMBuildCall2(builder, LLVMGlobalGetValueType(finalfn), finalfn, NULL, 0, "");
    LLVMBuildRet(builder, result);
    LLVMDisposeBuilder(builder);
}

// Generate the program
void genlProgram(GenState *gen, ProgramNode *pgm) {

    assert(pgm->tag == ProgramTag);
    gen->module = LLVMModuleCreateWithNameInContext(gen->opt->srcname, gen->context);
    // The target comes before any IR: the builder and the passes fold sizes,
    // offsets and alignments against the module's layout, and a module without
    // one gets LLVM's default, where i64 aligns to 4
    LLVMSetTarget(gen->module, gen->opt->triple);
    char *layout = LLVMCopyStringRepOfTargetData(gen->datalayout);
    LLVMSetDataLayout(gen->module, layout);
    LLVMDisposeMessage(layout);
    if (gen->opt->debuginfo) {
        // Windows' debugger and profiler tools read CodeView, which the linker
        // writes out as a PDB; without this flag LLVM emits DWARF into the COFF
        // object, which the linker ignores
        if (strstr(gen->opt->triple, "windows") != NULL)
            LLVMAddModuleFlag(gen->module, LLVMModuleFlagBehaviorWarning, "CodeView", 8,
                LLVMValueAsMetadata(LLVMConstInt(LLVMInt32TypeInContext(gen->context), 1, 0)));
        // Bitcode read back without this flag loses its debug info as being
        // of no known version: the ThinLTO link reads bitcode
        if (gen->opt->lto)
            LLVMAddModuleFlag(gen->module, LLVMModuleFlagBehaviorWarning, "Debug Info Version", 18,
                LLVMValueAsMetadata(LLVMConstInt(LLVMInt32TypeInContext(gen->context), LLVMDebugMetadataVersion(), 0)));
        gen->dibuilder = LLVMCreateDIBuilder(gen->module);
        gen->difiles = NULL;
        memset(gen->ditypes, 0, sizeof(gen->ditypes));
        gen->inlinedepth = 0;
        gen->difile = LLVMDIBuilderCreateFile(gen->dibuilder, gen->opt->srcpath, strlen(gen->opt->srcpath), ".", 1);
        // The compile unit is attached to the module; nothing reads it back
        LLVMDIBuilderCreateCompileUnit(gen->dibuilder, LLVMDWARFSourceLanguageC,
            gen->difile, "Cone compiler", 13, 0, "", 0, 0, "", 0, LLVMDWARFEmissionFull, 0, 0, 0, "", 0, "", 0);
    }

    // A library exports what its root and submodules define (dclIsExported).
    // The root is the program's first module, added before core (parsePgm).
    gen->libroot = gen->opt->library ? (ModuleNode*)nodesGet(pgm->modules, 0) : NULL;
    gen->pgm = pgm;
    gen->stitch[0] = gen->stitch[1] = NULL;
    gen->entrymain = NULL;
    gen->symnodes = newNodes(64);
    gen->tyrectypes = NULL;
    gen->tyrecs = NULL;
    gen->tyreccnt = gen->tyrecmax = 0;
    gen->tyrecnothing = NULL;
    gen->tyrecuntraced = NULL;
    memset(&gen->roots, 0, sizeof(GenRoots));
    gen->rootmaps = 0;
    gen->entries = NULL;
    gen->entrycnt = gen->entrymax = 0;
    gen->gpusites = NULL;

    // First, generate global symbols for all modules, so that forward references succeed
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(pgm->modules, cnt, nodesp)) {
        ModuleNode *mod = (ModuleNode*)*nodesp;
        int16_t generating = mod->flags & FlagGenMod;
        // A generic module is compiled only as its instances: each is a module
        // of the program (pgmTypeCheck), generated in every object that uses
        // it. So is each of its submodules, as each instance's copy
        if (modIsTemplate(mod))
            continue;

        uint32_t icnt;
        INode **inodesp;
        for (nodesFor(mod->nodes, icnt, inodesp)) {
            // generate node's global name only if not a private name in a non-generating module
            if (generating || !inodeIsPrivate(*inodesp))
                genlGlobalSyms(gen, *inodesp);
        }
    }

    // Now generate implementation logic, including function logic or var init
    for (nodesFor(pgm->modules, cnt, nodesp)) {
        ModuleNode *mod = (ModuleNode*)*nodesp;
        if (modIsTemplate(mod))
            continue;

        // Generate implementation only for module(s) flagged for generation,
        // and of any other module, only the instances this compile made of its
        // generics
        uint32_t icnt;
        INode **inodesp;
        for (nodesFor(mod->nodes, icnt, inodesp)) {
            if (mod->flags & FlagGenMod)
                genlGlobalImpl(gen, *inodesp);
            else
                genlImportedInstances(gen, *inodesp);
        }
    }

    // Last, the entry round the program's 'main', and the stitched init and
    // final it and any call asked for, once every module's lifecycle functions
    // have their symbols
    genlEntry(gen);
    genlCtors(gen);
    genlStitch(gen, 0);
    genlStitch(gen, 1);

    if (gen->opt->layout)
        genlLayoutReport(gen, pgm);

    if (gen->opt->debuginfo)
        LLVMDIBuilderFinalize(gen->dibuilder);
}

// Use provided options (triple, etc.) to creation a machine
LLVMTargetMachineRef genlCreateMachine(ConeOptions *opt) {
    char *err;
    LLVMTargetRef target;
    LLVMCodeGenOptLevel opt_level;
    LLVMRelocMode reloc;
    LLVMTargetMachineRef machine;

    LLVMInitializeAllTargetInfos();
    LLVMInitializeAllTargetMCs();
    LLVMInitializeAllTargets();
    LLVMInitializeAllAsmPrinters();
    LLVMInitializeAllAsmParsers();

    // Find target for the specified triple
    if (!opt->triple)
        opt->triple = LLVMGetDefaultTargetTriple();
    if (LLVMGetTargetFromTriple(opt->triple, &target, &err) != 0) {
        errorMsg(ErrorGenErr, "Could not create target: %s", err);
        LLVMDisposeMessage(err);
        return NULL;
    }

    // Create a specific target machine
    opt_level = opt->release? LLVMCodeGenLevelAggressive : LLVMCodeGenLevelNone;
    // Position independent where asked, for a library, and by default on Linux:
    // the usual Linux C compiler links a position independent executable, which
    // refuses an object that is not (--nopic opts out)
    int linux_pic = !opt->nopic && strstr(opt->triple, "linux") != NULL;
    reloc = (opt->pic || opt->library || linux_pic)? LLVMRelocPIC : LLVMRelocDefault;
    // The CPU is the portable baseline unless named. 'native', which LLVM's
    // target machine does not know, is this machine's CPU and every feature it
    // has, as clang's -march=native means
    if (!opt->cpu)
        opt->cpu = "generic";
    else if (strcmp(opt->cpu, "native") == 0) {
        opt->cpu = LLVMGetHostCPUName();
        if (!opt->features)
            opt->features = LLVMGetHostCPUFeatures();
    }
    if (!opt->features)
        opt->features = "";
    if (!(machine = LLVMCreateTargetMachine(target, opt->triple, opt->cpu, opt->features, opt_level, reloc, LLVMCodeModelDefault))) {
        errorMsg(ErrorGenErr, "Could not create target machine");
        return NULL;
    }

    return machine;
}

// Generate requested object file
void genlOut(ConeOptions *opt, char *objpath, char *asmpath, LLVMModuleRef mod, LLVMTargetMachineRef machine) {
    char *err;

    // Generate assembly file if requested. LLVM's SPIR-V backend rewrites the
    // module it emits (its intrinsics, its own types), and crashes emitting
    // that again, so on a GPU target the assembly is emitted from a copy, by
    // a target machine of its own: the backend keeps what it learns of a
    // module in the machine's subtarget, keyed by addresses, and a second
    // module emitted by one machine, the copy disposed between, now and then
    // met a stale entry at a reused address and failed to select (genlGpuOut)
    if (asmpath) {
        int gpu = strncmp(LLVMGetTarget(mod), "spirv", 5) == 0;
        LLVMModuleRef asmmod = gpu ? LLVMCloneModule(mod) : mod;
        LLVMTargetMachineRef asmmachine = gpu ? genlCreateMachine(opt) : machine;
        if (asmmachine && LLVMTargetMachineEmitToFile(asmmachine, asmmod, asmpath, LLVMAssemblyFile, &err) != 0) {
            errorMsg(ErrorGenErr, "Could not emit asm file: %s", err);
            LLVMDisposeMessage(err);
        }
        if (gpu) {
            LLVMDisposeModule(asmmod);
            if (asmmachine)
                LLVMDisposeTargetMachine(asmmachine);
        }
    }

    // Generate .o or .obj file
    if (LLVMTargetMachineEmitToFile(machine, mod, objpath, LLVMObjectFile, &err) != 0) {
        errorMsg(ErrorGenErr, "Could not emit obj file: %s", err);
        LLVMDisposeMessage(err);
    }
}

// *********************
// GPU targets: every function inlined, and none calling itself
// *********************

// The functions this object defines, in an open-addressed table by their LLVM
// value, each with its state in the walk of who calls whom
typedef struct {
    LLVMValueRef *fns;
    uint8_t *state;         // 0 not yet walked, 1 on the walk's path, 2 walked
    uint32_t mask;
    LLVMValueRef *path;     // the walk's path, outermost caller first
    uint32_t depth;
} GenlCallWalk;

static uint32_t genlCallSlot(GenlCallWalk *walk, LLVMValueRef fn) {
    uint32_t i = (uint32_t)(((uintptr_t)fn >> 4) * 2654435761u) & walk->mask;
    while (walk->fns[i] && walk->fns[i] != fn)
        i = (i + 1) & walk->mask;
    return i;
}

// A function's name and line, for the message: its declaration's where the
// compiler has one, else its symbol
static void genlCallName(GenState *gen, LLVMValueRef fn, char *buf, size_t size) {
    INode *owner = genlSymOwner(gen, fn);
    size_t len;
    if (owner && owner->tag == FnDclTag)
        snprintf(buf, size, "'%s' (line %u)", &((FnDclNode*)owner)->namesym->namestr, owner->linenbr);
    else
        snprintf(buf, size, "'%s'", LLVMGetValueName2(fn, &len));
}

// Report the cycle on the walk's path from 'head', which the function last on
// the path calls
static void genlRecursion(GenState *gen, GenlCallWalk *walk, LLVMValueRef head) {
    char chain[1024];
    char name[256];
    size_t used = 0;
    uint32_t from = 0;
    while (walk->path[from] != head)
        ++from;
    chain[0] = '\0';
    for (uint32_t i = from; i < walk->depth && used < sizeof(chain) - 1; ++i) {
        genlCallName(gen, walk->path[i], name, sizeof(name));
        used += snprintf(chain + used, sizeof(chain) - used, "%s%s", i == from ? "" : i == from + 1 ? " calls " : ", which calls ", name);
    }
    if (used < sizeof(chain) - 1)
        snprintf(chain + used, sizeof(chain) - used, walk->depth - from > 1 ? ", which calls it again" : " calls itself");
    INode *owner = genlSymOwner(gen, head);
    const char *msg = "On a GPU target a function may not call itself, directly or through others: every function is inlined there, and Vulkan's SPIR-V allows no recursion. %s.";
    if (owner)
        errorMsgNode(owner, ErrorGpuRecursion, msg, chain);
    else
        errorMsg(ErrorGpuRecursion, msg, chain);
}

static void genlCallWalk(GenState *gen, GenlCallWalk *walk, LLVMValueRef fn) {
    walk->state[genlCallSlot(walk, fn)] = 1;
    walk->path[walk->depth++] = fn;
    for (LLVMBasicBlockRef blk = LLVMGetFirstBasicBlock(fn); blk; blk = LLVMGetNextBasicBlock(blk)) {
        for (LLVMValueRef inst = LLVMGetFirstInstruction(blk); inst; inst = LLVMGetNextInstruction(inst)) {
            if (!LLVMIsACallInst(inst))
                continue;
            LLVMValueRef callee = LLVMGetCalledValue(inst);
            if (!LLVMIsAFunction(callee) || LLVMIsDeclaration(callee))
                continue;
            uint8_t *state = &walk->state[genlCallSlot(walk, callee)];
            if (*state == 1)
                genlRecursion(gen, walk, callee);
            else if (*state == 0)
                genlCallWalk(gen, walk, callee);
        }
    }
    walk->state[genlCallSlot(walk, fn)] = 2;
    --walk->depth;
}

// Each expansion of an inline function on a GPU target: the function expanded
// and the one it was expanded into (an inline function has no function of its
// own, and its body is reached as the function holding it is)
typedef struct {
    FnDclNode *inlined;
    LLVMValueRef into;
} GenlInlineEdge;
static GenlInlineEdge *genlInlineEdges = NULL;
static uint32_t genlInlineCnt = 0;
static uint32_t genlInlineCap = 0;

void genlGpuInlineNote(GenState *gen, FnDclNode *fndcl) {
    if (genlInlineCnt > 0 && genlInlineEdges[genlInlineCnt - 1].inlined == fndcl
        && genlInlineEdges[genlInlineCnt - 1].into == gen->fn)
        return;
    if (genlInlineCnt == genlInlineCap) {
        genlInlineCap = genlInlineCap ? genlInlineCap * 2 : 256;
        GenlInlineEdge *grown = (GenlInlineEdge *)memAllocBlk(genlInlineCap * sizeof(GenlInlineEdge));
        if (genlInlineCnt)
            memcpy(grown, genlInlineEdges, genlInlineCnt * sizeof(GenlInlineEdge));
        genlInlineEdges = grown;
    }
    genlInlineEdges[genlInlineCnt].inlined = fndcl;
    genlInlineEdges[genlInlineCnt].into = gen->fn;
    ++genlInlineCnt;
}

// The functions a kernel calls, directly or through others, by the same table
typedef struct {
    GenlCallWalk *walk;
    uint8_t *seen;
} GenlGpuReach;

static void genlGpuReachFrom(GenlGpuReach *reach, LLVMValueRef fn) {
    uint32_t slot = genlCallSlot(reach->walk, fn);
    if (reach->seen[slot])
        return;
    reach->seen[slot] = 1;
    for (LLVMBasicBlockRef blk = LLVMGetFirstBasicBlock(fn); blk; blk = LLVMGetNextBasicBlock(blk)) {
        for (LLVMValueRef inst = LLVMGetFirstInstruction(blk); inst; inst = LLVMGetNextInstruction(inst)) {
            if (!LLVMIsACallInst(inst))
                continue;
            LLVMValueRef callee = LLVMGetCalledValue(inst);
            if (LLVMIsAFunction(callee) && !LLVMIsDeclaration(callee))
                genlGpuReachFrom(reach, callee);
        }
    }
}

// Whether a kernel reaches the function. One that has no function in this
// object was generated for no call (a call of it would have made one), and is
// not reached
static int genlGpuReached(void *ctx, FnDclNode *fndcl) {
    GenlGpuReach *reach = (GenlGpuReach *)ctx;
    LLVMValueRef fn = (LLVMValueRef)fndcl->llvmvar;
    if (fn != NULL) {
        uint32_t slot = genlCallSlot(reach->walk, fn);
        if (reach->walk->fns[slot] == fn)
            return reach->seen[slot];
    }
    // An inline function: reached where the function holding an expansion is.
    // Expansions inside expansions are noted against the function holding both
    for (uint32_t i = 0; i < genlInlineCnt; ++i) {
        if (genlInlineEdges[i].inlined != fndcl)
            continue;
        uint32_t slot = genlCallSlot(reach->walk, genlInlineEdges[i].into);
        if (reach->walk->fns[slot] == genlInlineEdges[i].into && reach->seen[slot])
            return 1;
    }
    return 0;
}

// A GPU has no call stack to speak of, and Vulkan's SPIR-V types a pointer by
// the memory it points into: only with every call inlined does each borrow
// have one origin, whose address space LLVM's inference then settles. So
// every function this object defines is marked 'alwaysinline', which the
// always-inliner honours at every optimization level (genpgm), and one that
// calls itself, which no inliner can remove, is refused.
static void genlGpuCalls(GenState *gen) {
    uint32_t nfns = 0;
    for (LLVMValueRef fn = LLVMGetFirstFunction(gen->module); fn; fn = LLVMGetNextFunction(fn)) {
        if (!LLVMIsDeclaration(fn))
            ++nfns;
    }
    GenlCallWalk walk;
    uint32_t cap = 16;
    while (cap < nfns * 2)
        cap <<= 1;
    walk.mask = cap - 1;
    walk.fns = (LLVMValueRef *)memAllocBlk(cap * sizeof(LLVMValueRef));
    walk.state = (uint8_t *)memAllocBlk(cap);
    walk.path = (LLVMValueRef *)memAllocBlk((nfns + 1) * sizeof(LLVMValueRef));
    walk.depth = 0;
    memset(walk.fns, 0, cap * sizeof(LLVMValueRef));
    memset(walk.state, 0, cap);
    for (LLVMValueRef fn = LLVMGetFirstFunction(gen->module); fn; fn = LLVMGetNextFunction(fn)) {
        if (LLVMIsDeclaration(fn))
            continue;
        walk.fns[genlCallSlot(&walk, fn)] = fn;
        // A kernel is what everything is inlined into (genlgpu.c)
        int kernel = 0;
        for (uint32_t e = 0; e < gen->entrycnt; ++e)
            kernel = kernel || gen->entries[e].kernel == fn;
        if (!kernel)
            genlFnAttr(gen, fn, "alwaysinline");
    }
    for (LLVMValueRef fn = LLVMGetFirstFunction(gen->module); fn; fn = LLVMGetNextFunction(fn)) {
        if (!LLVMIsDeclaration(fn) && walk.state[genlCallSlot(&walk, fn)] == 0)
            genlCallWalk(gen, &walk, fn);
    }
    // What flow held back of core's own functions (loanGpuHeldFlush) is refused
    // for those a kernel reaches: the same calls, walked from each kernel
    GenlGpuReach reach;
    reach.walk = &walk;
    reach.seen = (uint8_t *)memAllocBlk(cap);
    memset(reach.seen, 0, cap);
    for (uint32_t e = 0; e < gen->entrycnt; ++e) {
        if (gen->entries[e].kernel && !LLVMIsDeclaration(gen->entries[e].kernel))
            genlGpuReachFrom(&reach, gen->entries[e].kernel);
    }
    loanGpuHeldFlush(genlGpuReached, &reach);
}

// LLVM 23's SPIR-V backend mishandles a struct or array held as one value (a
// first-class aggregate) wherever more than one instruction carries it: a phi
// of one crashes its pointer-cast legalisation when an incoming value is a
// parameter; its structurizer breaks dominance when an incoming value is a
// constant, or when the value is made in a loop and used after it; and it
// breaks a function returning a struct taken whole out of another. So on a
// GPU target, after optimization, every aggregate is carried as its scalar
// leaves: a phi or select of one becomes one per leaf, inserting and
// extracting parts only renames leaves, and a use that takes the value whole
// (a return, a store, a call) gets it rebuilt from its leaves just before it.
// What makes an aggregate (a parameter, a load, a call) has its leaves
// extracted just after it. One of more leaves than this is left whole.
#define GenlAggMaxLeaves 256

typedef struct {
    LLVMValueRef key;       // an aggregate value
    LLVMValueRef *leaves;   // its scalar leaves, in field order
} GenlAggSlot;

// Each aggregate's leaves, in an open-addressed table by its LLVM value
typedef struct {
    GenlAggSlot *slots;
    uint32_t mask;
    uint32_t used;
} GenlAggMap;

static int genlIsAggType(LLVMTypeRef type) {
    LLVMTypeKind kind = LLVMGetTypeKind(type);
    return kind == LLVMStructTypeKind || kind == LLVMArrayTypeKind;
}

// The number of scalar leaves of a type, nested aggregates flattened
static uint32_t genlAggLeafCount(LLVMTypeRef type) {
    switch (LLVMGetTypeKind(type)) {
    case LLVMStructTypeKind: {
        uint32_t n = 0;
        unsigned cnt = LLVMCountStructElementTypes(type);
        for (unsigned i = 0; i < cnt && n <= GenlAggMaxLeaves; ++i)
            n += genlAggLeafCount(LLVMStructGetTypeAtIndex(type, i));
        return n;
    }
    case LLVMArrayTypeKind: {
        uint64_t len = LLVMGetArrayLength2(type);
        uint32_t each = len ? genlAggLeafCount(LLVMGetElementType(type)) : 0;
        if (each == 0)
            return 0;
        return len > GenlAggMaxLeaves || len * each > GenlAggMaxLeaves ? GenlAggMaxLeaves + 1 : (uint32_t)(len * each);
    }
    default:
        return 1;
    }
}

static uint32_t genlAggElemCount(LLVMTypeRef type) {
    return LLVMGetTypeKind(type) == LLVMStructTypeKind
        ? LLVMCountStructElementTypes(type) : (uint32_t)LLVMGetArrayLength2(type);
}

static LLVMTypeRef genlAggElemType(LLVMTypeRef type, uint32_t i) {
    return LLVMGetTypeKind(type) == LLVMStructTypeKind
        ? LLVMStructGetTypeAtIndex(type, i) : LLVMGetElementType(type);
}

// The leaves of a value, extracted at the builder's position, or of a
// constant, folded
static void genlAggSplit(GenState *gen, LLVMValueRef val, LLVMValueRef **leaves) {
    LLVMTypeRef type = LLVMTypeOf(val);
    if (!genlIsAggType(type)) {
        *(*leaves)++ = val;
        return;
    }
    // A part with no leaves, an empty struct or a zero-length array, is
    // neither taken out nor put back: the backend cannot select a value of
    // no size
    uint32_t cnt = genlAggElemCount(type);
    for (uint32_t i = 0; i < cnt; ++i) {
        if (genlAggLeafCount(genlAggElemType(type, i)) == 0)
            continue;
        LLVMValueRef elem = LLVMIsAConstant(val)
            ? LLVMGetAggregateElement(val, i)
            : LLVMBuildExtractValue(gen->builder, val, i, "");
        genlAggSplit(gen, elem, leaves);
    }
}

// An aggregate of a type built from its leaves at the builder's position
static LLVMValueRef genlAggBuild(GenState *gen, LLVMTypeRef type, LLVMValueRef **leaves) {
    if (!genlIsAggType(type))
        return *(*leaves)++;
    LLVMValueRef agg = LLVMGetPoison(type);
    uint32_t cnt = genlAggElemCount(type);
    for (uint32_t i = 0; i < cnt; ++i) {
        if (genlAggLeafCount(genlAggElemType(type, i)) > 0)
            agg = LLVMBuildInsertValue(gen->builder, agg, genlAggBuild(gen, genlAggElemType(type, i), leaves), i, "");
    }
    return agg;
}

// Whether a value is an aggregate this carries as leaves
static int genlAggCarried(LLVMValueRef val) {
    LLVMTypeRef type = LLVMTypeOf(val);
    return genlIsAggType(type) && genlAggLeafCount(type) <= GenlAggMaxLeaves;
}

static GenlAggSlot *genlAggSlot(GenlAggMap *map, LLVMValueRef key) {
    uint32_t i = (uint32_t)(((uintptr_t)key >> 4) * 2654435761u) & map->mask;
    while (map->slots[i].key && map->slots[i].key != key)
        i = (i + 1) & map->mask;
    return &map->slots[i];
}

// Room for a value's leaves, which it is then filled in
static LLVMValueRef *genlAggPut(GenlAggMap *map, LLVMValueRef key) {
    if ((map->used + 1) * 2 > map->mask + 1) {
        GenlAggSlot *old = map->slots;
        uint32_t oldcap = map->mask + 1;
        map->mask = oldcap * 2 - 1;
        map->slots = (GenlAggSlot *)calloc(oldcap * 2, sizeof(GenlAggSlot));
        for (uint32_t i = 0; i < oldcap; ++i) {
            if (old[i].key)
                *genlAggSlot(map, old[i].key) = old[i];
        }
        free(old);
    }
    uint32_t nleaves = genlAggLeafCount(LLVMTypeOf(key));
    GenlAggSlot *slot = genlAggSlot(map, key);
    slot->key = key;
    slot->leaves = (LLVMValueRef *)malloc((nleaves ? nleaves : 1) * sizeof(LLVMValueRef));
    ++map->used;
    return slot->leaves;
}

// The first leaf of the part of an aggregate type an index path names, and
// that part's type
static uint32_t genlAggPathLeaf(LLVMTypeRef type, const unsigned *idx, unsigned nidx, LLVMTypeRef *part) {
    uint32_t first = 0;
    for (unsigned d = 0; d < nidx; ++d) {
        for (unsigned i = 0; i < idx[d]; ++i)
            first += genlAggLeafCount(genlAggElemType(type, i));
        type = genlAggElemType(type, idx[d]);
    }
    *part = type;
    return first;
}

static LLVMValueRef *genlAggLeaves(GenState *gen, GenlAggMap *map, LLVMValueRef fn, LLVMValueRef val);

// A scalar as a leaf: a scalar taken out of a carried aggregate is that
// aggregate's leaf
static LLVMValueRef genlAggScalar(GenState *gen, GenlAggMap *map, LLVMValueRef fn, LLVMValueRef val) {
    if (!LLVMIsAExtractValueInst(val) || !genlAggCarried(LLVMGetOperand(val, 0)))
        return val;
    LLVMValueRef agg = LLVMGetOperand(val, 0);
    LLVMTypeRef part;
    uint32_t first = genlAggPathLeaf(LLVMTypeOf(agg), LLVMGetIndices(val), LLVMGetNumIndices(val), &part);
    return genlAggLeaves(gen, map, fn, agg)[first];
}

// The leaves of a carried aggregate, found once
static LLVMValueRef *genlAggLeaves(GenState *gen, GenlAggMap *map, LLVMValueRef fn, LLVMValueRef val) {
    GenlAggSlot *slot = genlAggSlot(map, val);
    if (slot->key)
        return slot->leaves;
    LLVMTypeRef type = LLVMTypeOf(val);
    uint32_t nleaves = genlAggLeafCount(type);
    LLVMValueRef *leaves;

    // Putting a part in renames the part's leaves
    if (LLVMIsAInsertValueInst(val)) {
        LLVMValueRef *from = genlAggLeaves(gen, map, fn, LLVMGetOperand(val, 0));
        LLVMTypeRef part;
        uint32_t first = genlAggPathLeaf(type, LLVMGetIndices(val), LLVMGetNumIndices(val), &part);
        LLVMValueRef elem = LLVMGetOperand(val, 1);
        LLVMValueRef scalar = NULL;
        LLVMValueRef *partleaves = genlIsAggType(part)
            ? genlAggLeaves(gen, map, fn, elem)
            : (scalar = genlAggScalar(gen, map, fn, elem), &scalar);
        leaves = genlAggPut(map, val);
        memcpy(leaves, from, nleaves * sizeof(LLVMValueRef));
        memcpy(leaves + first, partleaves, genlAggLeafCount(part) * sizeof(LLVMValueRef));
        return leaves;
    }

    // Taking a part out of a carried aggregate is a range of its leaves
    if (LLVMIsAExtractValueInst(val) && genlAggCarried(LLVMGetOperand(val, 0))) {
        LLVMValueRef agg = LLVMGetOperand(val, 0);
        LLVMValueRef *from = genlAggLeaves(gen, map, fn, agg);
        LLVMTypeRef part;
        uint32_t first = genlAggPathLeaf(LLVMTypeOf(agg), LLVMGetIndices(val), LLVMGetNumIndices(val), &part);
        leaves = genlAggPut(map, val);
        memcpy(leaves, from + first, nleaves * sizeof(LLVMValueRef));
        return leaves;
    }

    // A select of aggregates is a select per leaf
    if (LLVMIsASelectInst(val)) {
        LLVMValueRef *iftrue = genlAggLeaves(gen, map, fn, LLVMGetOperand(val, 1));
        LLVMValueRef *iffalse = genlAggLeaves(gen, map, fn, LLVMGetOperand(val, 2));
        leaves = genlAggPut(map, val);
        LLVMPositionBuilderBefore(gen->builder, val);
        for (uint32_t i = 0; i < nleaves; ++i)
            leaves[i] = LLVMBuildSelect(gen->builder, LLVMGetOperand(val, 0), iftrue[i], iffalse[i], "");
        return leaves;
    }

    // A constant's are folded; what else makes an aggregate (a parameter, a
    // load, a call) has its leaves extracted just after it
    leaves = genlAggPut(map, val);
    if (LLVMIsAArgument(val)) {
        // After the entry block's allocas, which stay first
        LLVMBasicBlockRef entry = LLVMGetEntryBasicBlock(fn);
        LLVMValueRef first = LLVMGetFirstInstruction(entry);
        while (LLVMIsAAllocaInst(first))
            first = LLVMGetNextInstruction(first);
        LLVMPositionBuilder(gen->builder, entry, first);
    }
    else if (!LLVMIsAConstant(val))
        LLVMPositionBuilder(gen->builder, LLVMGetInstructionParent(val), LLVMGetNextInstruction(val));
    LLVMValueRef *next = leaves;
    genlAggSplit(gen, val, &next);
    return leaves;
}

static int genlAggRenames(LLVMValueRef inst) {
    return (LLVMIsAInsertValueInst(inst) || LLVMIsAExtractValueInst(inst)
        || LLVMIsAPHINode(inst) || LLVMIsASelectInst(inst)) && genlAggCarried(inst);
}

static void genlGpuAggregatesFn(GenState *gen, GenlAggMap *map, LLVMValueRef fn) {
    // The carried aggregates: parameters and instructions
    uint32_t navail = 64, nvals = 0;
    LLVMValueRef *vals = (LLVMValueRef *)malloc(navail * sizeof(LLVMValueRef));
    unsigned nparams = LLVMCountParams(fn);
    for (unsigned i = 0; i < nparams; ++i) {
        if (nvals == navail)
            vals = (LLVMValueRef *)realloc(vals, (navail *= 2) * sizeof(LLVMValueRef));
        if (genlAggCarried(LLVMGetParam(fn, i)))
            vals[nvals++] = LLVMGetParam(fn, i);
    }
    for (LLVMBasicBlockRef blk = LLVMGetFirstBasicBlock(fn); blk; blk = LLVMGetNextBasicBlock(blk)) {
        for (LLVMValueRef inst = LLVMGetFirstInstruction(blk); inst; inst = LLVMGetNextInstruction(inst)) {
            if (nvals == navail)
                vals = (LLVMValueRef *)realloc(vals, (navail *= 2) * sizeof(LLVMValueRef));
            if (genlAggCarried(inst))
                vals[nvals++] = inst;
        }
    }
    if (nvals == 0) {
        free(vals);
        return;
    }

    // Each aggregate phi becomes a phi per leaf, all made before any is
    // filled, since a loop's phis take each other
    for (uint32_t v = 0; v < nvals; ++v) {
        LLVMValueRef phi = vals[v];
        if (!LLVMIsAPHINode(phi))
            continue;
        uint32_t nleaves = genlAggLeafCount(LLVMTypeOf(phi));
        LLVMValueRef *typed = (LLVMValueRef *)malloc((nleaves ? nleaves : 1) * sizeof(LLVMValueRef));
        LLVMValueRef *next = typed;
        genlAggSplit(gen, LLVMGetPoison(LLVMTypeOf(phi)), &next);
        LLVMValueRef *leaves = genlAggPut(map, phi);
        LLVMPositionBuilderBefore(gen->builder, phi);
        for (uint32_t i = 0; i < nleaves; ++i)
            leaves[i] = LLVMBuildPhi(gen->builder, LLVMTypeOf(typed[i]), "");
        free(typed);
    }
    for (uint32_t v = 0; v < nvals; ++v) {
        LLVMValueRef phi = vals[v];
        if (!LLVMIsAPHINode(phi))
            continue;
        uint32_t nleaves = genlAggLeafCount(LLVMTypeOf(phi));
        LLVMValueRef *leaves = genlAggLeaves(gen, map, fn, phi);
        unsigned nin = LLVMCountIncoming(phi);
        for (unsigned in = 0; in < nin; ++in) {
            LLVMBasicBlockRef inblk = LLVMGetIncomingBlock(phi, in);
            LLVMValueRef *src = genlAggLeaves(gen, map, fn, LLVMGetIncomingValue(phi, in));
            for (uint32_t i = 0; i < nleaves; ++i)
                LLVMAddIncoming(leaves[i], &src[i], &inblk, 1);
        }
    }

    // Every use of a carried aggregate: a part taken out is its leaf, what
    // renames leaves needs nothing, and anything else gets it rebuilt
    uint32_t ndead = 0, deadavail = 64;
    LLVMValueRef *dead = (LLVMValueRef *)malloc(deadavail * sizeof(LLVMValueRef));
    for (uint32_t v = 0; v < nvals; ++v) {
        LLVMValueRef val = vals[v];
        uint32_t nusers = 0;
        for (LLVMUseRef use = LLVMGetFirstUse(val); use; use = LLVMGetNextUse(use))
            ++nusers;
        LLVMValueRef *users = (LLVMValueRef *)malloc((nusers ? nusers : 1) * sizeof(LLVMValueRef));
        nusers = 0;
        for (LLVMUseRef use = LLVMGetFirstUse(val); use; use = LLVMGetNextUse(use))
            users[nusers++] = LLVMGetUser(use);
        for (uint32_t u = 0; u < nusers; ++u) {
            LLVMValueRef user = users[u];
            if (!LLVMIsAInstruction(user) || genlAggRenames(user))
                continue;
            if (LLVMIsAExtractValueInst(user) && !genlIsAggType(LLVMTypeOf(user))) {
                LLVMValueRef leaf = genlAggScalar(gen, map, fn, user);
                if (leaf == user)       // one extracted here, as a leaf
                    continue;
                LLVMReplaceAllUsesWith(user, leaf);
                if (ndead == deadavail)
                    dead = (LLVMValueRef *)realloc(dead, (deadavail *= 2) * sizeof(LLVMValueRef));
                dead[ndead++] = user;
                continue;
            }
            if (LLVMIsAPHINode(user))   // an aggregate phi too large to carry
                continue;
            LLVMValueRef *next = genlAggLeaves(gen, map, fn, val);
            LLVMPositionBuilderBefore(gen->builder, user);
            LLVMValueRef whole = genlAggBuild(gen, LLVMTypeOf(val), &next);
            int nops = LLVMGetNumOperands(user);
            for (int op = 0; op < nops; ++op) {
                if (LLVMGetOperand(user, op) == val)
                    LLVMSetOperand(user, op, whole);
            }
        }
        free(users);
    }

    // What carried the aggregates whole is now unused: the scalars taken out,
    // then the renamings, latest first, once the phis among them, which may
    // take each other, take nothing
    for (uint32_t d = 0; d < ndead; ++d)
        LLVMInstructionEraseFromParent(dead[d]);
    for (uint32_t v = 0; v < nvals; ++v) {
        LLVMValueRef phi = vals[v];
        if (!LLVMIsAPHINode(phi))
            continue;
        unsigned nin = LLVMCountIncoming(phi);
        for (unsigned in = 0; in < nin; ++in)
            LLVMSetOperand(phi, in, LLVMGetPoison(LLVMTypeOf(phi)));
    }
    int erased;
    do {
        erased = 0;
        for (uint32_t v = nvals; v-- > 0;) {
            LLVMValueRef val = vals[v];
            if (val && !LLVMIsAArgument(val) && genlAggRenames(val) && !LLVMGetFirstUse(val)) {
                LLVMInstructionEraseFromParent(val);
                vals[v] = NULL;
                erased = 1;
            }
        }
    } while (erased);
    free(dead);
    free(vals);
}

// How many first fields down from 'outer' 'inner' is (0 when they are the
// same type), or -1 when it is not there: a pointer to the one is a pointer
// to the other, but not to SPIR-V
static int genlFirstFieldDepth(LLVMTypeRef outer, LLVMTypeRef inner) {
    int depth = 0;
    while (outer != inner) {
        LLVMTypeKind kind = LLVMGetTypeKind(outer);
        if (kind == LLVMStructTypeKind && LLVMCountStructElementTypes(outer) > 0)
            outer = LLVMStructGetTypeAtIndex(outer, 0);
        else if (kind == LLVMArrayTypeKind)
            outer = LLVMGetElementType(outer);
        else
            return -1;
        ++depth;
    }
    return depth;
}

// The type an address computation reaches
static LLVMTypeRef genlGepResultType(LLVMValueRef gep) {
    LLVMTypeRef type = LLVMGetGEPSourceElementType(gep);
    int nops = LLVMGetNumOperands(gep);
    for (int op = 2; op < nops; ++op) {
        if (LLVMGetTypeKind(type) == LLVMStructTypeKind)
            type = LLVMStructGetTypeAtIndex(type, (unsigned)LLVMConstIntGetZExtValue(LLVMGetOperand(gep, op)));
        else
            type = LLVMGetElementType(type);
    }
    return type;
}

// The type a pointer parameter points to, as its uses agree on it: the one
// every type it is used as is a first field of, or NULL
static LLVMTypeRef genlParamPointee(LLVMValueRef param) {
    LLVMTypeRef pointee = NULL;
    for (LLVMUseRef use = LLVMGetFirstUse(param); use; use = LLVMGetNextUse(use)) {
        LLVMValueRef user = LLVMGetUser(use);
        LLVMTypeRef type;
        if (LLVMIsAGetElementPtrInst(user) && LLVMGetOperand(user, 0) == param)
            type = LLVMGetGEPSourceElementType(user);
        else if (LLVMIsALoadInst(user))
            type = LLVMTypeOf(user);
        else if (LLVMIsAStoreInst(user) && LLVMGetOperand(user, 1) == param)
            type = LLVMTypeOf(LLVMGetOperand(user, 0));
        else
            continue;
        if (pointee == NULL || genlFirstFieldDepth(type, pointee) >= 0)
            pointee = type;
        else if (genlFirstFieldDepth(pointee, type) < 0)
            return NULL;
    }
    return pointee;
}

// The type a pointer is known to point to, or NULL
LLVMTypeRef genlGpuPointee(LLVMValueRef ptr) {
    if (LLVMIsAAllocaInst(ptr))
        return LLVMGetAllocatedType(ptr);
    if (LLVMIsAGetElementPtrInst(ptr))
        return genlGepResultType(ptr);
    if (LLVMIsAGlobalVariable(ptr))
        return LLVMGlobalGetValueType(ptr);
    if (LLVMIsAArgument(ptr))
        return genlParamPointee(ptr);
    // A storage buffer's element (genlgpu.c), its run-time array's element type
    LLVMValueRef callee = LLVMIsACallInst(ptr) ? LLVMGetCalledValue(ptr) : NULL;
    if (callee && LLVMIsAFunction(callee)
        && LLVMGetIntrinsicID(callee) == LLVMLookupIntrinsicID("llvm.spv.resource.getpointer", 28)) {
        LLVMTypeRef contents = LLVMGetTargetExtTypeTypeParam(LLVMTypeOf(LLVMGetOperand(ptr, 0)), 0);
        return LLVMGetTypeKind(contents) == LLVMArrayTypeKind ? LLVMGetElementType(contents) : NULL;
    }
    return NULL;
}

// LLVM 23's SPIR-V backend types a pointer by the address computations made
// from it, and with opaque pointers LLVM drops one whose indices are all
// zero (instsimplify, GVN and the inliner each fold it): a struct's first
// field is then read through the struct's own pointer, and an array field
// indexed from it, so the backend indexes the struct itself (by a run-time
// index, or past a scalar) and the module is refused. So on a GPU target,
// after optimization, a load, store or address computation using a pointer
// as a type it holds as a first field gets the zero indices put back.
static void genlGpuRetypeFn(GenState *gen, LLVMValueRef fn) {
    LLVMTypeRef i32 = LLVMInt32TypeInContext(gen->context);
    LLVMValueRef zero = LLVMConstInt(i32, 0, 0);
    for (LLVMBasicBlockRef blk = LLVMGetFirstBasicBlock(fn); blk; blk = LLVMGetNextBasicBlock(blk)) {
        LLVMValueRef inst = LLVMGetFirstInstruction(blk);
        while (inst) {
            LLVMValueRef next = LLVMGetNextInstruction(inst);
            int ptrop;
            LLVMTypeRef used;
            if (LLVMIsALoadInst(inst)) {
                ptrop = 0;
                used = LLVMTypeOf(inst);
            }
            else if (LLVMIsAStoreInst(inst)) {
                ptrop = 1;
                used = LLVMTypeOf(LLVMGetOperand(inst, 0));
            }
            else if (LLVMIsAGetElementPtrInst(inst)) {
                ptrop = 0;
                used = LLVMGetGEPSourceElementType(inst);
            }
            else if (LLVMIsAAtomicRMWInst(inst) || LLVMIsAAtomicCmpXchgInst(inst)) {
                // An Atomic[T]'s value is its first field
                ptrop = 0;
                used = LLVMTypeOf(LLVMGetOperand(inst, 1));
            }
            else {
                inst = next;
                continue;
            }
            LLVMValueRef ptr = LLVMGetOperand(inst, ptrop);
            LLVMTypeRef pointee = genlGpuPointee(ptr);
            int depth = pointee ? genlFirstFieldDepth(pointee, used) : -1;
            // The other way about: GVN takes two addresses that are one
            // number for one value, so an array field's address can be its
            // first element's, then indexed as the array; the first
            // element's address, its trailing zero indices dropped, is the
            // array's
            int outer = depth < 0 && pointee && LLVMIsAGetElementPtrInst(ptr) ? genlFirstFieldDepth(used, pointee) : -1;
            if (outer > 0) {
                int nbase = LLVMGetNumOperands(ptr);
                int zeros = 0;
                while (zeros < outer && nbase - 1 - zeros >= 2) {
                    LLVMValueRef op = LLVMGetOperand(ptr, nbase - 1 - zeros);
                    if (!LLVMIsAConstantInt(op) || LLVMConstIntGetZExtValue(op) != 0)
                        break;
                    ++zeros;
                }
                if (zeros == outer && nbase <= 64) {
                    LLVMValueRef idx[64];
                    int n = 0;
                    for (int op = 1; op < nbase - zeros; ++op)
                        idx[n++] = LLVMGetOperand(ptr, op);
                    LLVMPositionBuilderBefore(gen->builder, inst);
                    LLVMSetOperand(inst, ptrop, LLVMBuildInBoundsGEP2(gen->builder,
                        LLVMGetGEPSourceElementType(ptr), LLVMGetOperand(ptr, 0), idx, n, ""));
                }
            }
            if (depth <= 0) {
                inst = next;
                continue;
            }
            LLVMValueRef idx[64];
            if (depth > 60) {
                inst = next;
                continue;
            }
            LLVMPositionBuilderBefore(gen->builder, inst);
            if (LLVMIsAGetElementPtrInst(inst)) {
                // An address computation starting at its pointer, not from
                // it, is rebuilt from the type its pointer is known to point to
                int nops = LLVMGetNumOperands(inst);
                LLVMValueRef first = LLVMGetOperand(inst, 1);
                if (!LLVMIsAConstantInt(first) || LLVMConstIntGetZExtValue(first) != 0 || depth + nops > 60) {
                    inst = next;
                    continue;
                }
                int n = 0;
                idx[n++] = first;
                for (int d = 0; d < depth; ++d)
                    idx[n++] = zero;
                for (int op = 2; op < nops; ++op)
                    idx[n++] = LLVMGetOperand(inst, op);
                LLVMValueRef gep = LLVMIsInBounds(inst)
                    ? LLVMBuildInBoundsGEP2(gen->builder, pointee, ptr, idx, n, "")
                    : LLVMBuildGEP2(gen->builder, pointee, ptr, idx, n, "");
                LLVMReplaceAllUsesWith(inst, gep);
                LLVMInstructionEraseFromParent(inst);
            }
            else {
                idx[0] = zero;
                for (int d = 0; d < depth; ++d)
                    idx[d + 1] = zero;
                LLVMSetOperand(inst, ptrop, LLVMBuildInBoundsGEP2(gen->builder, pointee, ptr, idx, depth + 1, ""));
            }
            inst = next;
        }
    }
}

// LLVM 23's SPIR-V backend crashes in its pointer-cast legalisation on an
// address computed from one made in another block, from a parameter, once
// the function has returned early twice. So on a GPU target an address
// computed from another starting at it (its first index zero) is computed
// in one step from where that one starts, as instcombine would have it; and
// one computed by stepping from another made in another block computes that
// other again just before it.
static void genlGpuGepChainsFn(GenState *gen, LLVMValueRef fn) {
    for (LLVMBasicBlockRef blk = LLVMGetFirstBasicBlock(fn); blk; blk = LLVMGetNextBasicBlock(blk)) {
        LLVMValueRef inst = LLVMGetFirstInstruction(blk);
        while (inst) {
            LLVMValueRef next = LLVMGetNextInstruction(inst);
            LLVMValueRef base = LLVMIsAGetElementPtrInst(inst) ? LLVMGetOperand(inst, 0) : NULL;
            if (!base || !LLVMIsAGetElementPtrInst(base)) {
                inst = next;
                continue;
            }
            LLVMValueRef first = LLVMGetOperand(inst, 1);
            int nbase = LLVMGetNumOperands(base);
            int nops = LLVMGetNumOperands(inst);
            if (LLVMIsAConstantInt(first) && LLVMConstIntGetZExtValue(first) == 0
                && LLVMGetGEPSourceElementType(inst) == genlGepResultType(base) && nbase + nops <= 64) {
                LLVMValueRef idx[64];
                int n = 0;
                for (int op = 1; op < nbase; ++op)
                    idx[n++] = LLVMGetOperand(base, op);
                for (int op = 2; op < nops; ++op)
                    idx[n++] = LLVMGetOperand(inst, op);
                LLVMPositionBuilderBefore(gen->builder, inst);
                LLVMTypeRef type = LLVMGetGEPSourceElementType(base);
                LLVMValueRef ptr = LLVMGetOperand(base, 0);
                LLVMValueRef gep = LLVMIsInBounds(inst) && LLVMIsInBounds(base)
                    ? LLVMBuildInBoundsGEP2(gen->builder, type, ptr, idx, n, "")
                    : LLVMBuildGEP2(gen->builder, type, ptr, idx, n, "");
                LLVMReplaceAllUsesWith(inst, gep);
                LLVMInstructionEraseFromParent(inst);
                if (!LLVMGetFirstUse(base))
                    LLVMInstructionEraseFromParent(base);
                // The merged address may itself start from another
                inst = gep;
                continue;
            }
            // Stepping from an address made elsewhere: make it again here
            LLVMValueRef user = inst;
            while (LLVMIsAGetElementPtrInst(base) && LLVMGetInstructionParent(base) != blk) {
                LLVMValueRef copy = LLVMInstructionClone(base);
                LLVMPositionBuilderBefore(gen->builder, user);
                LLVMInsertIntoBuilder(gen->builder, copy);
                LLVMSetOperand(user, 0, copy);
                if (!LLVMGetFirstUse(base))
                    LLVMInstructionEraseFromParent(base);
                user = copy;
                base = LLVMGetOperand(copy, 0);
            }
            inst = next;
        }
    }
}

static void genlGpuAggregates(GenState *gen) {
    GenlAggMap map;
    map.mask = 255;
    map.used = 0;
    map.slots = (GenlAggSlot *)calloc(map.mask + 1, sizeof(GenlAggSlot));
    LLVMSetCurrentDebugLocation2(gen->builder, NULL);
    for (LLVMValueRef fn = LLVMGetFirstFunction(gen->module); fn; fn = LLVMGetNextFunction(fn)) {
        if (LLVMIsDeclaration(fn))
            continue;
        genlGpuBufferAccess(gen, fn);
        genlGpuAggregatesFn(gen, &map, fn);
        genlGpuRetypeFn(gen, fn);
        genlGpuGepChainsFn(gen, fn);
        for (uint32_t i = 0; i <= map.mask; ++i)
            free(map.slots[i].leaves);
        memset(map.slots, 0, (map.mask + 1) * sizeof(GenlAggSlot));
        map.used = 0;
    }
    free(map.slots);
}

// Does every basic block of every function this object defines hold exactly
// one terminator, as its last instruction? LLVM's verifier says so too, but it
// runs only with --verify; this runs on every compile, so a path generation
// failed to end where it jumped is a compiler defect reported, not a
// miscompile. Each block that breaks the rule is reported, with its function.
static int genlCheckBlockEnds(GenState *gen) {
    int good = 1;
    for (LLVMValueRef fn = LLVMGetFirstFunction(gen->module); fn; fn = LLVMGetNextFunction(fn)) {
        if (LLVMIsDeclaration(fn))
            continue;
        for (LLVMBasicBlockRef blk = LLVMGetFirstBasicBlock(fn); blk; blk = LLVMGetNextBasicBlock(blk)) {
            uint32_t terms = 0;
            int lastterm = 0;
            for (LLVMValueRef inst = LLVMGetFirstInstruction(blk); inst; inst = LLVMGetNextInstruction(inst)) {
                lastterm = LLVMIsATerminatorInst(inst) != NULL;
                terms += lastterm;
            }
            if (terms == 1 && lastterm)
                continue;
            size_t fnlen;
            const char *fnname = LLVMGetValueName2(fn, &fnlen);
            errorMsg(ErrorUnreachable,
                "Compiler defect: generation left block '%s' of function '%.*s' with %u terminators%s. Please report this, with the source that provoked it.",
                LLVMGetBasicBlockName(blk), (int)fnlen, fnname, terms,
                terms > 0 && !lastterm ? ", the last of its instructions not one" : "");
            good = 0;
        }
    }
    return good;
}

// Does a value of this type occupy no memory (an empty struct, 'void', an
// array of none or of such)?
static int genlIsZeroSize(GenState *gen, LLVMTypeRef type) {
    return LLVMTypeIsSized(type) && LLVMStoreSizeOfType(gen->datalayout, type) == 0;
}

// Delete every load and store of a zero-size value. Expression generation
// reads and writes a value of any type alike, but one of no size moves no
// bytes, and LLVM's address sanitizer checks such an access as touching the
// byte at the address and the one before it, so that one at either edge of a
// heap block is reported though nothing is read or written. A load's uses
// take the zero value, which is the only value its type has.
// A volatile access of no size goes too: zero bytes touch no device
static void genlDropZeroAccesses(GenState *gen) {
    for (LLVMValueRef fn = LLVMGetFirstFunction(gen->module); fn; fn = LLVMGetNextFunction(fn)) {
        for (LLVMBasicBlockRef bb = LLVMGetFirstBasicBlock(fn); bb; bb = LLVMGetNextBasicBlock(bb)) {
            LLVMValueRef next;
            for (LLVMValueRef inst = LLVMGetFirstInstruction(bb); inst; inst = next) {
                next = LLVMGetNextInstruction(inst);
                if (LLVMIsALoadInst(inst) && genlIsZeroSize(gen, LLVMTypeOf(inst)))
                    LLVMReplaceAllUsesWith(inst, LLVMConstNull(LLVMTypeOf(inst)));
                else if (!(LLVMIsAStoreInst(inst) && genlIsZeroSize(gen, LLVMTypeOf(LLVMGetOperand(inst, 0)))))
                    continue;
                LLVMInstructionEraseFromParent(inst);
            }
        }
    }
}

// The passes '--sanitize' adds to the end of the module's pipeline, as text
// that follows the pipeline's own, "" for none. A sanitizer's pass adds its
// checks to the loads and stores of every function that carries its attribute.
// 'leak' has none: it only looks for lost blocks at exit, and its runtime, the
// only one its link takes, lacks the functions a check calls. A GPU target has
// no runtime for a check to call.
//
// A --lto pre-link does again, after the sanitizer's pass, what LLVM's pre-link
// pipeline does for the ThinLTO link: names the globals that pass left unnamed
// and gives a GUID to what it made. Without the names the link crashes, and
// without the GUIDs the module summary's writer does
#define LTO_LINK_PASSES ",canonicalize-aliases,name-anon-globals,assign-guid"
static const char *genlSanitizePasses(ConeOptions *opt) {
    if (!opt->sanitize || opt->gpu)
        return "";
    if (strcmp(opt->sanitize, "address") == 0)
        return opt->lto ? ",asan" LTO_LINK_PASSES : ",asan";
    if (strcmp(opt->sanitize, "thread") == 0)
        return opt->lto ? ",tsan-module,function(tsan)" LTO_LINK_PASSES : ",tsan-module,function(tsan)";
    return "";
}

// Generate IR nodes into LLVM IR using LLVM
void genpgm(GenState *gen, ProgramNode *pgm) {
    char *err;

    // Generate IR to LLVM IR
    genlProgram(gen, pgm);
    if (gen->opt->gpu && !errors)
        genlGpuCalls(gen);
    // Generation failed before the walk of what a kernel reaches: report the
    // GPU refusals flow held (loanGpuHeldFlush), as a failed analysis does
    else if (gen->opt->gpu)
        loanGpuHeldFlush(NULL, NULL);

    // Generation reports only what makes an object wrong -- a C name declared
    // two ways (genlClaimSymbol); on a GPU target, a global holding a borrow
    // (genlGloVar) or a function calling itself (genlGpuCalls) -- so nothing
    // is emitted after one
    if (errors) {
        LLVMDisposeModule(gen->module);
        return;
    }

    // Every basic block generation made ends in its one terminator, before
    // LLVM is handed the module, since LLVM reads a block's last instruction
    // as its terminator and silently drops whatever terminator came before it
    genlSettleUnreached(gen);
    if (!genlCheckBlockEnds(gen)) {
        LLVMDisposeModule(gen->module);
        return;
    }

    // Every aggregate value too large to carry whole is moved into memory and
    // copied there (genlaggcopy.c). Not on a GPU target, where 'memcpy' is
    // not legal and its own pipeline breaks every aggregate into scalars
    if (!gen->opt->gpu)
        genlAggCopies(gen);

    // No load or store of a zero-size value is left, on any target
    genlDropZeroAccesses(gen);

    // --sanitize: a sanitizer's pass instruments only the functions that carry
    // its attribute, so every function this module defines (generic instances,
    // the C entry and helpers included) takes it. The pass runs at the end of
    // the pipeline below (genlSanitizePasses). 'leak' checks heap blocks at exit
    // and instruments nothing, so it has no pass: it takes the address attribute
    // and the link flag.
    if (gen->opt->sanitize) {
        const char *attrname = strcmp(gen->opt->sanitize, "thread") == 0? "sanitize_thread" : "sanitize_address";
        LLVMAttributeRef attr = LLVMCreateEnumAttribute(gen->context,
            LLVMGetEnumAttributeKindForName(attrname, strlen(attrname)), 0);
        for (LLVMValueRef fn = LLVMGetFirstFunction(gen->module); fn; fn = LLVMGetNextFunction(fn))
            if (LLVMCountBasicBlocks(fn) > 0)
                LLVMAddAttributeAtIndex(fn, LLVMAttributeFunctionIndex, attr);
    }

    // Verify generated IR
    if (gen->opt->verify) {
        timerBegin(VerifyTimer);
        char *error = NULL;
        LLVMVerifyModule(gen->module, LLVMReturnStatusAction, &error);
        if (error) {
            if (*error)
                errorMsg(ErrorGenErr, "Module verification failed:\n%s", error);
            LLVMDisposeMessage(error);
        }
    }

    // --check: everything above is what generation can refuse. Nothing after
    // it reports a user's error, but a GPU target's own pipeline below, which
    // is what refuses a kernel's slice or atomic, so that target goes on
    if (gen->opt->check && !gen->opt->gpu) {
        LLVMDisposeModule(gen->module);
        return;
    }

    // Serialize the LLVM IR, if requested
    if (!gen->opt->check && gen->opt->print_llvmir && LLVMPrintModuleToFile(gen->module, fileMakePath(gen->opt->output, gen->opt->srcname, "preir"), &err) != 0) {
        errorMsg(ErrorGenErr, "Could not emit pre-ir file: %s", err);
        LLVMDisposeMessage(err);
    }

    // Optimize the generated LLVM IR, through LLVM's new pass manager. A
    // release build runs LLVM's standard O3 pipeline (what clang's -O3 runs:
    // inlining, SROA, instcombine, LICM, unrolling, the loop and SLP
    // vectorizers), given the target machine, so that every cost model is the
    // CPU's that --cpu and --features name. O3 costs about 6% more compile time
    // and exe size than O2, for what generation.md's section 2 measures.
    // Generation marks no float operation fast or contractable, so nothing
    // reorders a float sum. A debug
    // build first drops what no live symbol reaches (globaldce: a definition
    // with internal, private or linkonce linkage that nothing refers to, and
    // then what only it referred to, which a release build's O3 does too),
    // then only simplifies the control flow graph, each function in turn,
    // with no target machine. It promotes no stack slot to a register (no
    // mem2reg, sroa or gvn): a variable's debug info declares its slot, which
    // a debugger reads anywhere in the function; promoted, the variable is
    // readable only while its value happens to sit in a register, or not at
    // all. So a helper holding the
    // calls of one OS, which only the other OS's branch of an 'if' on a
    // constant of the build calls, is no part of the object in a debug build
    // either, and the symbols it names need not exist. The roots are the
    // symbols the object makes visible, which genlLinkage decided -- 'main',
    // a public C-named definition, a library's exports (and so the module
    // lifecycle functions its importers call by name) -- and whatever they
    // refer to: a vtable, a function whose address is taken, a closure.
    //
    // A GPU target's pipeline is its own at every optimization level, debug
    // too, since without it the module is not valid SPIR-V: inline every
    // call (genlGpuCalls), break each struct and array into separate values
    // (so a struct holding a reference dissolves into locals; sroa runs twice,
    // instsimplify between, since a closure's struct of borrows is first built
    // as one value whose parts instsimplify extracts, and only then is a local
    // it borrows, a slice, a candidate to break up), and infer each
    // pointer's address space from its origin, given the target machine
    // (genlLLVMOptions names the flat space); then fold what that leaves,
    // with instsimplify and not instcombine, which rewrites a field's address
    // as a byte offset from its struct's, an address LLVM 23's SPIR-V backend
    // crashes on; and last, make the control flow structured, each branch
    // merging before the next is taken (structurizecfg), since that backend's
    // own structurizer leaves a chain of early returns, or a loop's body
    // returning early, as a module the validator refuses. structurizecfg
    // takes no switch, and makes each of a switch's branches 'br i1 undef',
    // so a switch is first made a tree of branches (lower-switch): simplifycfg
    // makes one of an if-else if chain on one integer. And every loop is first
    // given a preheader (loop-simplify), as LLVM's own GPU pipelines give
    // structurizecfg every loop: simplifycfg folds away the empty block
    // before a loop, and a loop entered straight from a conditional branch
    // (a loop in an 'if', a failed check leaving it by another way) is
    // structured with a back edge that always exits, so the loop runs once
    // and what follows it is skipped. A release build adds
    // the usual optimizations. Then what is left of a struct or array value
    // is carried as its scalar leaves, and every field's address is computed
    // from its struct's type (genlGpuAggregates).
    //
    // A kernel is settled between the two halves of the GPU pipeline
    // (genlGpuEntries): once everything is inlined into it, and before its
    // control flow is structured, since a failed check's record ends in a
    // return of its own. What that leaves unused goes with it.
    //
    // '--sanitize' adds its pass to the end of whichever CPU pipeline runs, as
    // clang places it: what the optimizer removes is not checked, and the
    // optimizer does not see the checks (genlSanitizePasses).
    timerBegin(OptTimer);
    const char *pipeline = gen->opt->gpu
        ? (gen->opt->release
            ? "always-inline,function(sroa,instsimplify,sroa,infer-address-spaces,instsimplify,reassociate,gvn,simplifycfg)"
            : "always-inline,function(sroa,instsimplify,sroa,infer-address-spaces,instsimplify,simplifycfg)")
        : gen->opt->release
        ? (gen->opt->lto ? "thinlto-pre-link<O3>" : "default<O3>")
        : "globaldce,function(simplifycfg)";
    char passes[256];
    snprintf(passes, sizeof(passes), "%s%s", pipeline, genlSanitizePasses(gen->opt));
    LLVMPassBuilderOptionsRef passopts = LLVMCreatePassBuilderOptions();
    LLVMErrorRef passerr = LLVMRunPasses(gen->module, passes,
        gen->opt->gpu || gen->opt->release ? gen->machine : NULL, passopts);
    int refused = 0;
    if (gen->opt->gpu && !passerr) {
        int before = errors;
        if (gen->entrycnt > 0)
            genlGpuEntries(gen);
        refused = errors != before;
        if (!refused)
            passerr = LLVMRunPasses(gen->module,
                gen->entrycnt > 0 ? "globaldce,function(infer-address-spaces,instsimplify,adce,lower-switch,loop-simplify,structurizecfg)"
                    : "function(lower-switch,loop-simplify,structurizecfg)",
                gen->machine, passopts);
    }
    LLVMDisposePassBuilderOptions(passopts);
    if (passerr) {
        char *msg = LLVMGetErrorMessage(passerr);
        errorMsg(ErrorGenErr, "Could not optimize: %s", msg);
        LLVMDisposeErrorMessage(msg);
    }
    // A kernel's slice that came from nowhere it can be indexed was refused
    // (genlGpuEntries), and nothing is emitted
    if (refused) {
        LLVMDisposeModule(gen->module);
        return;
    }
    if (gen->opt->gpu && !passerr) {
        genlGpuAggregates(gen);
        genlGpuSignedRem(gen);
        // Each atomic's scope and ordering, from the memory it acts on; one in
        // a kernel on memory no other invocation reaches is refused, and
        // nothing is emitted
        int atomicsok = 1;
        for (LLVMValueRef fn = LLVMGetFirstFunction(gen->module); fn; fn = LLVMGetNextFunction(fn)) {
            if (LLVMIsDeclaration(fn))
                continue;
            FnDclNode *kernel = NULL;
            for (uint32_t e = 0; e < gen->entrycnt; ++e)
                if (gen->entries[e].kernel == fn)
                    kernel = gen->entries[e].fndcl;
            atomicsok = genlGpuAtomics(gen, fn, kernel) && atomicsok;
        }
        if (!atomicsok) {
            LLVMDisposeModule(gen->module);
            return;
        }
    }

    // --check ends here: what follows only writes
    if (gen->opt->check) {
        LLVMDisposeModule(gen->module);
        return;
    }

    // Serialize the LLVM IR, if requested
    if (gen->opt->print_llvmir && LLVMPrintModuleToFile(gen->module, fileMakePath(gen->opt->output, gen->opt->srcname, "ir"), &err) != 0) {
        errorMsg(ErrorGenErr, "Could not emit ir file: %s", err);
        LLVMDisposeMessage(err);
    }

    // Transform IR to target's ASM and OBJ. A SPIR-V target's object is a
    // SPIR-V module, named as shader tools name one
    timerBegin(CodeGenTimer);
    if (gen->opt->lto) {
        // The module goes on to a ThinLTO link (genlLtoLink), which makes the
        // object. A COMDAT named for a local symbol cannot survive that: the
        // link renames a local it must share with another module, and the
        // COMDAT then names a symbol that is not there ("Associative COMDAT
        // symbol does not exist" for the first string literal).
        for (LLVMValueRef g = LLVMGetFirstGlobal(gen->module); g; g = LLVMGetNextGlobal(g))
            if (LLVMGetComdat(g) && genlIsLocalLinkage(LLVMGetLinkage(g)))
                LLVMSetComdat(g, NULL);
        for (LLVMValueRef f = LLVMGetFirstFunction(gen->module); f; f = LLVMGetNextFunction(f))
            if (LLVMGetComdat(f) && genlIsLocalLinkage(LLVMGetLinkage(f)))
                LLVMSetComdat(f, NULL);
        char lerr[512];
        char *bcpath = fileMakePath(gen->opt->output, gen->opt->srcname, "bc");
        if (genlWriteThinBitcode(gen->module, bcpath, lerr, sizeof lerr))
            errorMsg(ErrorGenErr, "Could not emit bitcode file: %s", lerr);
    } else if (gen->machine) {
        char *objfile = gen->opt->wasm? "wasm" : gen->opt->gpu? "spv" : objext;
        char *asmfile = gen->opt->wasm? "wat" : gen->opt->gpu? "spvasm" : asmext;
        char *objpath = fileMakePath(gen->opt->output, gen->opt->srcname, objfile);
        char *asmpath = gen->opt->print_asm? fileMakePath(gen->opt->output, gen->opt->srcname, asmfile) : NULL;
        if (gen->opt->vulkan)
            genlGpuOut(gen, objpath, asmpath);
        else
            genlOut(gen->opt, objpath, asmpath, gen->module, gen->machine);
    }

    LLVMDisposeModule(gen->module);
    // LLVMContextDispose(gen.context);  // Only need if we created a new context
}

// Setup LLVM generation, ensuring we know intended target
// Which COMDAT selection kinds this target's object format will lower. Both
// restrictions are hard errors inside LLVM's backend rather than something it
// works around, and the C API exposes no object-format query, so ask the triple.
static int genlComdatSupport(char *triple) {
    if (strstr(triple, "wasm") || strstr(triple, "emscripten"))
        return ComdatMergeOnly;
    // Mach-O needs none: its assembler emits .subsections_via_symbols, which
    // already lets the linker strip a symbol at a time
    if (strstr(triple, "darwin") || strstr(triple, "apple")
        || strstr(triple, "macos") || strstr(triple, "ios"))
        return ComdatNone;
    return ComdatFull;
}

// Hand LLVM the command-line options named by the environment variable
// CONE_LLVM_OPTIONS, separated by spaces, as a testing aid: for instance
// '-force-opaque-pointers', which LLVM 13 reads when it creates its context.
// So this runs before anything creates one.  A compile (genSetup) and the
// ThinLTO link (genlLtoLink) both call it.
//
// A GPU target adds one of its own. Every Cone reference is in address space
// 0, and a global's address is cast there where it is taken (genlVarSym), for
// LLVM's address-space inference to undo once every call is inlined. That
// inference rewrites only casts into the target's flat address space, which
// for SPIR-V's Vulkan form is 0 but for its OpenCL form is 4 (Generic), so 0
// is named the flat space for both. And machine CSE is off: LLVM 23's SPIR-V
// backend lets it hoist a computation both successors of a loop's header make
// into the header, after the OpLoopMerge it has already placed there, which
// must come just before the branch (a loop whose body and exit both scale a
// struct's field, once the struct is broken into values, is refused by the
// validator in a release build). Two of LLVM's code generation passes for a
// CPU are off too, since each rewrites addresses into what that backend
// crashes on under SPIR-V's logical addressing: loop strength reduction
// walks an array in a loop by a pointer stepped a byte count at a time; and
// after CodeGenPrepare, a field's address computed from a parameter in one
// block and used in another crashes its pointer-cast legalisation, and a loop
// whose body exits early from within a branch crashes its region splitting.
static void genlLLVMOptions(int gpu) {
    char *env = getenv("CONE_LLVM_OPTIONS");
    const char *argv[64];
    int argc = 0;
    argv[argc++] = "conec";
    if (gpu) {
        argv[argc++] = "-assume-default-is-flat-addrspace";
        argv[argc++] = "-disable-machine-cse";
        argv[argc++] = "-disable-lsr";
        argv[argc++] = "-disable-cgp";
    }
    if (env != NULL && *env != '\0') {
        char *opts = memAllocStr(env, strlen(env));
        char *next = strtok(opts, " ");
        while (next && argc < 64) {
            argv[argc++] = next;
            next = strtok(NULL, " ");
        }
    }
    if (argc > 1)
        LLVMParseCommandLineOptions(argc, argv, "");
}

void genSetup(GenState *gen, ConeOptions *opt) {
    gen->opt = opt;
    gen->libroot = NULL;
    gen->dropslow = NULL;
    gen->dropslowcnt = 0;
    gen->deferred = NULL;
    gen->deferredcnt = 0;
    gen->deferredmax = 0;
    gen->deferin = NULL;
    gen->unions = NULL;
    // A SPIR-V triple is a GPU target (the default triple is the host's, never
    // one). Type check's flow reads this before anything is generated.
    opt->gpu = opt->triple != NULL && strncmp(opt->triple, "spirv", 5) == 0;
    opt->vulkan = opt->gpu && strstr(opt->triple, "vulkan") != NULL;
    // ThinLTO bitcode is a release native compile's alone
    opt->lto = opt->lto && opt->release && !opt->gpu && !opt->wasm;
    // A native program carries debug info in a release build too, so a profiler
    // can name its functions (a PDB on Windows, DWARF in the ELF on Linux).
    // WebAssembly and SPIR-V output keep it for a debug build alone: a release
    // module is as small as it can be, and there is no tool to split it off.
    opt->debuginfo = !opt->strip_debug && (!opt->release || !(opt->wasm || opt->gpu));
    genlLLVMOptions(opt->gpu);
    // A crash inside LLVM then names the pass and the function it was in, as
    // llc's does, rather than ending conec without a word
    LLVMEnablePrettyStackTrace();

    LLVMTargetMachineRef machine = genlCreateMachine(opt);
    if (!machine)
        exit(ExitOpts);

    // Obtain data layout info, particularly pointer sizes
    gen->machine = machine;
    gen->datalayout = LLVMCreateTargetDataLayout(machine);
    // SPIR-V's Vulkan form addresses logically, with no pointer to measure,
    // and WebGPU has no 64-bit integer: a GPU's sizes and indices are 32 bits
    // there (WGSL's 'arrayLength' is a u32), so usize is
    opt->ptrsize = opt->vulkan ? 32 : LLVMPointerSize(gen->datalayout) << 3;

    gen->context = LLVMContextCreate();
    gen->builder = LLVMCreateBuilderInContext(gen->context);
    gen->fn = NULL;
    gen->fnblock = NULL;
    gen->fndcl = NULL;
    gen->exitzero = 0;
    gen->allocaPoint = NULL;
    gen->blockstack = memAllocBlk(sizeof(GenBlockState)*GenBlockStackMax);
    gen->blockstackcnt = 0;
    gen->temps = NULL;
    gen->tempcnt = 0;
    gen->tempmax = 0;
    gen->tempbase = 0;
    gen->unreached = NULL;
    gen->unreachedblks = NULL;
    gen->unreachedcnt = 0;
    gen->unreachedmax = 0;
    gen->seams = NULL;
    gen->resumeat = NULL;
    gen->resumeblk = NULL;
    gen->resumedest = NULL;
    gen->resumeheld = NULL;
    gen->resumeheldcnt = 0;
    gen->resumeslot = NULL;
    gen->flights = NULL;
    gen->flightcnt = 0;
    gen->flightmax = 0;
    gen->flightbase = 0;
    gen->awaitflights = 0;
    gen->awaitid = NULL;
    gen->pres = NULL;
    gen->precnt = 0;
    gen->premax = 0;
    gen->parbody = NULL;
    gen->genstep = NULL;
    gen->genself = NULL;
    gen->genswitch = NULL;
    gen->gendone = NULL;
    gen->genwake = NULL;
    gen->stepwake = NULL;
    gen->restep = NULL;
    gen->restepdata = NULL;

    gen->comdats = genlComdatSupport(opt->triple);   // genlCreateMachine filled in the default
    gen->cabi = genlCAbiTarget(opt->triple);
    gen->emptyStructType = genlEmptyStruct(gen);
}

void genClose(GenState *gen) {
    LLVMDisposeTargetMachine(gen->machine);
}

// The ThinLTO link of --lto-link: the bitcode files of 'files' (each a --lto
// compile's .bc), made into one native object each, <output>/<i>.<objext> for
// the i-th, by the optimiser's whole-program pass (genlThinLink, genllto.cpp).
// Kept whatever the modules do with them are 'main' and every global with a C
// name, which a C object (the runtime, a C package) may call. A symbol one
// module defines and another refers to is kept as far as one refers to it (a
// caller that inlines it needs no definition; one that calls it, or holds its
// address in a vtable, does).
// Returns 0, or 1 after reporting an error.
int genlLtoLink(ConeOptions *opt, int nfiles, char **files) {
    // The code the link generates takes CONE_LLVM_OPTIONS as a compile's does
    genlLLVMOptions(0);
    // The same target, CPU and relocation model a compile gets (this fills
    // opt->triple, cpu and features in)
    LLVMTargetMachineRef machine = genlCreateMachine(opt);
    if (!machine)
        return 1;
    LLVMDisposeTargetMachine(machine);
    int linux_pic = !opt->nopic && strstr(opt->triple, "linux") != NULL;
    const char *keep[] = { "main" };
    char err[512];
    // The link's cache of the objects it made is kept in the output folder, which
    // a build leaves alone from one link to the next
    const char *outdir = opt->output ? opt->output : ".";
    char *cachedir = memAllocStr(outdir, strlen(outdir) + 7);
    strcat(cachedir, "/cache");
    if (genlThinLink(outdir, "." objext, (const char **)files, nfiles,
            keep, 1, opt->cpu, opt->features, opt->pic || linux_pic, cachedir, err, sizeof err)) {
        errorMsg(ErrorGenErr, "Could not link bitcode: %s", err);
        return 1;
    }
    return 0;
}
